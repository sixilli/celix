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
#include "plugin/api_internal.h"
#include "plugin/plugin_install.h"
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
    Str argument;
} RunCommand;

// An event as it is handed to a plugin's handler.
typedef struct RunHandler {
    const Plugins *p;
    i32 function;
    const EditorEvent *event;
} RunHandler;

// Counts something wrong with a file or an entry, and logs it.
static void vproblem(Plugins *p, const char *fmt, va_list ap) VPRINTF_LIKE(2);
static void vproblem(Plugins *p, const char *fmt, va_list ap) {
    char text[sizeof p->first_problem];
    vsnprintf(text, sizeof text, fmt, ap);
    if (p->problems++ == 0) memcpy(p->first_problem, text, sizeof text);
    log_write(&p->log, LOG_ERROR, "%s", text);
}

static void problem(Plugins *p, const char *fmt, ...) PRINTF_LIKE(2, 3);
static void problem(Plugins *p, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vproblem(p, fmt, ap);
    va_end(ap);
}

void plugins_record_problem(Plugins *p, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vproblem(p, fmt, ap);
    va_end(ap);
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

const char *const PLUGINS_EVENT_NAMES[EDITOR_EVENT_KIND_COUNT + 1] = {
    [EDITOR_EVENT_BUFFER_OPENED] = "buffer_opened",
    [EDITOR_EVENT_BUFFER_SAVED] = "buffer_saved",
    [EDITOR_EVENT_BUFFER_CLOSED] = "buffer_closed",
    [EDITOR_EVENT_FILE_TYPE] = "file_type",
    [EDITOR_EVENT_MODE_CHANGED] = "mode_changed",
    [EDITOR_EVENT_BUFFER_CHANGED] = "buffer_changed",
    [EDITOR_EVENT_SELECTION_CHANGED] = "selection_changed",
    [EDITOR_EVENT_FOCUS_GAINED] = "focus_gained",
    [EDITOR_EVENT_FOCUS_LOST] = "focus_lost",
    [EDITOR_EVENT_LSP_ATTACHED] = "lsp_attached",
    [EDITOR_EVENT_DIAGNOSTICS_CHANGED] = "diagnostics_changed",
    [EDITOR_EVENT_BEFORE_QUIT] = "before_quit",
};

// The modes by the names a plugin knows them by.
static const char *const MODE_NAMES[MODE_COUNT] = {
    [MODE_NORMAL] = "normal", [MODE_INSERT] = "insert", [MODE_SELECT] = "select",
    [MODE_PROMPT] = "prompt", [MODE_PICKER] = "picker",
};

// The one way from here into Lua: interp_call with the editor's allowances,
// for `plugin` (NULL while an entry file is read). Tells the user once that a
// plugin is slow, and switches off a loaded plugin that the hard allowance or
// the memory cap has stopped PLUGINS_STRIKES times. `err` is as interp_call
// leaves it.
static void finish_enter(Plugins *p, Plugin *plugin, const char *who, const char *what,
                         const InterpCall *call, Status st, const Err *err) {
    if (!p->interp.call && p->temp_arena.base) arena_reset(&p->temp_arena);
    if (call->slow && plugin && !plugin->told_slow) {
        plugin->told_slow = true;
        if (call->api_call) {
            editor_notify(p->ed, MESSAGE_WARNING,
                          "Plugin %s is slow: %s (in %s) took %llu ms", who, what, call->api_call,
                          (unsigned long long)call->elapsed_ms);
            editor_message_at(p->ed, MESSAGE_WARNING,
                              "Plugin %s is slow: %s (in %s) took over %d ms", who, what,
                              call->api_call, (int)p->interp.soft_ms);
        } else {
            editor_notify(p->ed, MESSAGE_WARNING, "Plugin %s is slow: %s took %llu ms", who, what,
                          (unsigned long long)call->elapsed_ms);
            editor_message_at(p->ed, MESSAGE_WARNING, "Plugin %s is slow: %s took over %d ms", who,
                              what, (int)p->interp.soft_ms);
        }
    }
    if (st == CX_ERR_CANCELLED) {
        editor_notify(p->ed, MESSAGE_WARNING, "Plugin %s interrupted in %s (%llu ms)", who, what,
                      (unsigned long long)call->elapsed_ms);
    } else if (st == CX_ERR_TIMEOUT) {
        if (call->api_call) {
            editor_notify(p->ed, MESSAGE_ERROR,
                          "Plugin %s froze in %s (%s, %llu ms): see :plugin-log", who, what,
                          call->api_call, (unsigned long long)call->elapsed_ms);
        } else {
            editor_notify(p->ed, MESSAGE_ERROR, "Plugin %s froze in %s (%llu ms): see :plugin-log",
                          who, what, (unsigned long long)call->elapsed_ms);
        }
    }
    // What the stopped code held is garbage now; without this the next call
    // would start at the cap.
    if (st == CX_ERR_OOM) lua_gc(p->interp.lua, LUA_GCCOLLECT);
    if ((st == CX_ERR_TIMEOUT || st == CX_ERR_OOM) && plugin && plugin->state == PLUGIN_LOADED &&
        ++plugin->strikes >= PLUGINS_STRIKES) {
        plugin->state = PLUGIN_OFF;
        api_drop(p, plugin);
        snprintf(plugin->reason, sizeof plugin->reason, "stopped %d times, the last: %.150s",
                 PLUGINS_STRIKES, err->msg);
        log_write(&p->log, LOG_ERROR, "%s: switched off: %s", who, plugin->reason);
        editor_message(p->ed, true, "Plugin %s is switched off: %s", who, plugin->reason);
    }
}

static Status enter(Plugins *p, Plugin *plugin, const char *who, const char *what,
                    InterpBody body, void *arg, Err *err) {
    InterpCall call = {.who = who, .what = what, .owner = plugin,
                       .quiet = plugin && plugin->told_slow};
    Status st;

    p->interp.soft_ms = (u32)p->ed->plugin_soft_ms;
    p->interp.hard_ms = (u32)p->ed->plugin_hard_ms;
    st = interp_call(&p->interp, &call, body, arg, err);
    finish_enter(p, plugin, who, what, &call, st, err);
    return st;
}

void plugins_enter_resume(Plugins *p, Plugin *plugin, lua_State *co, const char *what, int nargs,
                          int *out_nresults, bool *out_yielded) {
    InterpCall call = {.who = plugin->name, .what = what, .owner = plugin,
                       .quiet = plugin->told_slow};
    Err err = {0};
    Status st;

    p->interp.soft_ms = (u32)p->ed->plugin_soft_ms;
    p->interp.hard_ms = (u32)p->ed->plugin_hard_ms;
    st = interp_resume(&p->interp, co, &call, nargs, out_nresults, out_yielded, &err);
    finish_enter(p, plugin, plugin->name, what, &call, st, &err);
    if (st != CX_OK && plugin->state == PLUGIN_LOADED) {
        editor_message(p->ed, true, "%s: %s", plugin->name, err.msg);
    }
}

typedef struct CallRefArgs {
    i32 ref;
    int (*push_args)(lua_State *lua, void *arg);
    void *arg;
} CallRefArgs;

static int body_call_ref(lua_State *lua) {
    const CallRefArgs *cr = lua_touserdata(lua, 1);
    int nargs = 0;
    lua_rawgeti(lua, LUA_REGISTRYINDEX, cr->ref);
    if (cr->push_args) nargs = cr->push_args(lua, cr->arg);
    lua_call(lua, nargs, 0);
    return 0;
}

Status plugins_call_ref(Plugins *p, Plugin *plugin, i32 ref, const char *what,
                        int (*push_args)(lua_State *lua, void *arg), void *arg) {
    CallRefArgs cr = {ref, push_args, arg};
    Err err = {0};
    Status st = enter(p, plugin, plugin->name, what, body_call_ref, &cr, &err);
    if (st != CX_OK && plugin->state == PLUGIN_LOADED) {
        editor_message(p->ed, true, "%s: %s", plugin->name, err.msg);
    }
    return st;
}

void plugins_flush_log(Plugins *p) {
    flush_log(p);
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

typedef struct LoadPlugin {
    Plugins *p;
    Plugin *plugin;
} LoadPlugin;

// Body: loads the plugin given, as the header says. If the entry declares a
// `schema` table (or the required module exports `options` / `schema`), `opts`
// is validated against it before calling `setup(opts)`.
static int body_load(lua_State *lua) {
    const LoadPlugin *lp = lua_touserdata(lua, 1);
    const Plugin *plugin = lp->plugin;
    int mod_idx = 0, schema_idx = 0, opts_idx = 0;

    lua_rawgeti(lua, LUA_REGISTRYINDEX, plugin->entry); // stack 2: entry
    if (lua_getfield(lua, 2, "setup") != LUA_TFUNCTION) {
        lua_pop(lua, 1);
        lua_getglobal(lua, "require");
        lua_pushstring(lua, plugin->module);
        lua_call(lua, 1, 1); // stack 3: module
        if (!lua_istable(lua, 3)) return 0;
        mod_idx = 3;
        if (lua_getfield(lua, 3, "setup") != LUA_TFUNCTION) return 0;
    }
    // Top of stack is now `setup`.
    if (lua_getfield(lua, 2, "schema") == LUA_TTABLE) {
        schema_idx = lua_gettop(lua);
    } else {
        lua_pop(lua, 1);
        if (mod_idx != 0) {
            if (lua_getfield(lua, mod_idx, "options") == LUA_TTABLE ||
                (lua_pop(lua, 1), lua_getfield(lua, mod_idx, "schema") == LUA_TTABLE)) {
                schema_idx = lua_gettop(lua);
            } else {
                lua_pop(lua, 1);
            }
        }
    }
    if (lua_getfield(lua, 2, "opts") == LUA_TNIL) {
        lua_pop(lua, 1);
        lua_newtable(lua);
    }
    opts_idx = lua_gettop(lua);
    if (schema_idx != 0) {
        api_validate_opts(lua, lp->p, plugin, schema_idx, opts_idx);
        lua_remove(lua, opts_idx);
        lua_remove(lua, schema_idx);
    }
    lua_call(lua, 1, 0);
    return 0;
}

// Runs the plugin's code, at its first trigger. One that fails is switched
// off and said so, by name.
static Status load(Plugins *p, Plugin *plugin) {
    LoadPlugin lp = {p, plugin};
    Err err = {0};
    u64 start_ns = clock_now_ns();
    Status st;

    plugin->state = PLUGIN_LOADING;
    st = enter(p, plugin, plugin->name, "load", body_load, &lp, &err);
    plugin->load_ns = clock_now_ns() - start_ns;
    if (st != CX_OK) {
        plugin->state = PLUGIN_FAILED;
        api_drop(p, plugin);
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
    Str word;
    isize at = 0;
    lua_Integer n = 0;
    lua_rawgeti(lua, LUA_REGISTRYINDEX, run->command->function);
    lua_createtable(lua, 0, 3);
    lua_pushinteger(lua, (lua_Integer)run->count);
    lua_setfield(lua, -2, "count");
    lua_pushlstring(lua, (const char *)run->argument.ptr, (size_t)run->argument.len);
    lua_setfield(lua, -2, "line");
    lua_newtable(lua);
    while ((word = str_next_word(run->argument, &at)).len > 0) {
        lua_pushlstring(lua, (const char *)word.ptr, (size_t)word.len);
        lua_rawseti(lua, -2, ++n);
    }
    lua_setfield(lua, -2, "args");
    lua_call(lua, 1, 0);
    return 0;
}

// What every command of a plugin is registered as: loads the plugin if this
// is its first use, then runs the function its code gave for the command
// if it was typed with as many arguments as it takes.
static Status run_command(const CommandContext *cc, void *user) {
    const PluginCommand *command = user;
    Plugins *p = command->plugins;
    Plugin *plugin = command->plugin;
    RunCommand run = {command, cc->count, cc->argument};
    Err err = {0};
    char what[96];
    isize args = 0, at = 0;
    Status st = CX_OK;

    while (str_next_word(cc->argument, &at).len > 0) args++;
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
    } else if (args < command->nargs_min ||
               (command->nargs_max >= 0 && args > command->nargs_max)) {
        if (command->nargs_max < 0) {
            editor_message(p->ed, true, "%s takes %d or more arguments", command->name,
                           (int)command->nargs_min);
        } else if (command->nargs_min == command->nargs_max) {
            editor_message(p->ed, true, "%s takes %d argument%s", command->name,
                           (int)command->nargs_min, command->nargs_min == 1 ? "" : "s");
        } else {
            editor_message(p->ed, true, "%s takes %d to %d arguments", command->name,
                           (int)command->nargs_min, (int)command->nargs_max);
        }
        st = CX_ERR_INVALID_ARG;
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
        api_must(lua, command_unregister(p->ed, name));
    } else {
        command = ARENA_NEW(p->perm, PluginCommand);
        if (!command) {
            *out_refusal = "cannot be added: out of memory";
            return NULL;
        }
        api_must(lua, str_to_cstr(p->perm, name, &text));
        *command = (PluginCommand){p, plugin, text, LUA_NOREF, 0, -1};
    }
    st = command_register(p->ed, p->perm, name, doc, run_command, command);
    if (st == CX_ERR_EXISTS) {
        *out_refusal = "is a command already, registered by something else";
        return NULL;
    }
    api_must(lua, st);
    if (!known) api_must(lua, ARRAY_PUSH(p->perm, &p->commands, &command));
    return command;
}

// Binds a key of an entry or of cx.keys, as `:bind` would.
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

// ---------------------------------------------------------------------------
// What Lua code can call
// ---------------------------------------------------------------------------

// cx.command(name, [{ doc = "...", nargs = ... },] function)
static int api_command(lua_State *lua) {
    Plugins *p = lua_touserdata(lua, lua_upvalueindex(1));
    int function = lua_gettop(lua) >= 3 ? 3 : 2;
    i32 nargs_min = 0, nargs_max = -1;
    Str name, doc = {0};
    const char *refusal = "";
    PluginCommand *command;
    Plugin *plugin;

    luaL_checkstring(lua, 1);
    name = api_str(lua, 1);
    if (function == 3) {
        int type;
        luaL_checktype(lua, 2, LUA_TTABLE);
        if (lua_getfield(lua, 2, "doc") == LUA_TSTRING) {
            doc = api_str(lua, -1);
        } else if (!lua_isnil(lua, -1)) {
            return luaL_error(lua, "cx.command: doc is a string");
        }
        type = lua_getfield(lua, 2, "nargs");
        if (type == LUA_TNUMBER && lua_isinteger(lua, -1) && lua_tointeger(lua, -1) >= 0 &&
            lua_tointeger(lua, -1) <= 100) {
            nargs_min = nargs_max = (i32)lua_tointeger(lua, -1);
        } else if (type == LUA_TSTRING && strcmp(lua_tostring(lua, -1), "?") == 0) {
            nargs_max = 1;
        } else if (type == LUA_TSTRING && strcmp(lua_tostring(lua, -1), "+") == 0) {
            nargs_min = 1;
        } else if (type != LUA_TNIL &&
                   !(type == LUA_TSTRING && strcmp(lua_tostring(lua, -1), "*") == 0)) {
            return luaL_error(lua, "cx.command: nargs is a number from 0 to 100, \"?\", \"*\" "
                                   "or \"+\"");
        }
    }
    luaL_checktype(lua, function, LUA_TFUNCTION);
    plugin = api_caller(lua, p, "cx.command");
    command = find_or_add_command(lua, p, plugin, name, doc, &refusal);
    if (!command) return luaL_error(lua, "cx.command: '%s' %s", lua_tostring(lua, 1), refusal);
    lua_pushvalue(lua, function);
    luaL_unref(lua, LUA_REGISTRYINDEX, command->function);
    command->function = luaL_ref(lua, LUA_REGISTRYINDEX);
    command->nargs_min = nargs_min;
    command->nargs_max = nargs_max;
    return 0;
}

// cx.on(event, function)
static int api_on(lua_State *lua) {
    Plugins *p = lua_touserdata(lua, lua_upvalueindex(1));
    int event = luaL_checkoption(lua, 1, NULL, PLUGINS_EVENT_NAMES);
    PluginHandler handler;

    luaL_checktype(lua, 2, LUA_TFUNCTION);
    handler.plugin = api_caller(lua, p, "cx.on");
    handler.event = (EditorEventKind)event;
    lua_pushvalue(lua, 2);
    handler.function = luaL_ref(lua, LUA_REGISTRYINDEX);
    api_must(lua, ARRAY_PUSH(p->perm, &p->handlers, &handler));
    return 0;
}

// Binds keys for the running plugin, as bind_key does, and keeps them to be
// bound again after a reload of the configuration. An error with what the
// parser of bindings said if that fails.
static void bind_plugin_key(lua_State *lua, Plugins *p, const PluginKey *key, const char *what) {
    Err err = {0};
    char reason[sizeof err.msg];
    Status st = bind_key(p, key, &err);
    if (st != CX_OK) {
        snprintf(reason, sizeof reason, "%s", err.msg[0] ? err.msg : status_name(st));
        api_error(lua, "%s: %s", what, reason);
    }
    api_must(lua, ARRAY_PUSH(p->perm, &p->keys, key));
}

// cx.keys.bind(mode, keys, command [, doc])
static int api_keys_bind(lua_State *lua) {
    Plugins *p = lua_touserdata(lua, lua_upvalueindex(1));
    const char *mode = luaL_checkstring(lua, 1), *keys = luaL_checkstring(lua, 2);
    const char *command = luaL_checkstring(lua, 3), *doc = luaL_optstring(lua, 4, NULL);
    PluginKey key = {api_caller(lua, p, "cx.keys.bind"), {0}, {0}};
    StrBuf line;

    strbuf_init(&line, p->perm);
    api_must(lua, strbuf_appendf(&line, "%s %s -> %s", mode, keys, command));
    key.binding = strbuf_str(&line);
    if (doc && doc[0]) {
        strbuf_init(&line, p->perm);
        api_must(lua, strbuf_appendf(&line, "%s %s +desc -> %s", mode, keys, doc));
        key.description = strbuf_str(&line);
    }
    bind_plugin_key(lua, p, &key, "cx.keys.bind");
    return 0;
}

// cx.keys.group(mode, keys, name): the name which-key shows for the keys
// that follow `keys`
static int api_keys_group(lua_State *lua) {
    Plugins *p = lua_touserdata(lua, lua_upvalueindex(1));
    const char *mode = luaL_checkstring(lua, 1), *keys = luaL_checkstring(lua, 2);
    const char *name = luaL_checkstring(lua, 3);
    PluginKey key = {api_caller(lua, p, "cx.keys.group"), {0}, {0}};
    StrBuf line;

    strbuf_init(&line, p->perm);
    api_must(lua, strbuf_appendf(&line, "%s %s +name -> %s", mode, keys, name));
    key.binding = strbuf_str(&line);
    bind_plugin_key(lua, p, &key, "cx.keys.group");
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

// print(...): what Lua's own would write to the terminal the editor draws
// on goes to the plugin log instead, as "<who>: <values>", the values
// separated by spaces (the log has no tabs).
static int api_print(lua_State *lua) {
    Plugins *p = lua_touserdata(lua, lua_upvalueindex(1));
    int count = lua_gettop(lua), i;
    luaL_Buffer line;

    luaL_buffinit(lua, &line);
    for (i = 1; i <= count; i++) {
        if (i > 1) luaL_addchar(&line, ' ');
        luaL_tolstring(lua, i, NULL);
        luaL_addvalue(&line);
    }
    luaL_pushresult(&line);
    log_write(&p->log, LOG_INFO, "%s: %s", p->interp.call ? p->interp.call->who : "celix",
              lua_tostring(lua, -1));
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
    name = api_str(lua, 1);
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
        {"command", api_command}, {"on", api_on}, {"notify", api_notify}, {NULL, NULL}};
    static const luaL_Reg KEYS[] = {
        {"bind", api_keys_bind}, {"group", api_keys_group}, {NULL, NULL}};
    Plugins *p = lua_touserdata(lua, 1);
    lua_Integer i;

    luaL_getsubtable(lua, LUA_REGISTRYINDEX, LUA_LOADED_TABLE);
    luaL_newlibtable(lua, FUNCTIONS);
    lua_pushlightuserdata(lua, p);
    luaL_setfuncs(lua, FUNCTIONS, 1);
    luaL_newlibtable(lua, KEYS);
    lua_pushlightuserdata(lua, p);
    luaL_setfuncs(lua, KEYS, 1);
    lua_setfield(lua, -2, "keys");
    api_open(lua, p);
    lua_createtable(lua, 0, 2);
    lua_pushinteger(lua, PLUGINS_API_VERSION);
    lua_setfield(lua, -2, "api");
    lua_pushstring(lua, CELIX_VERSION);
    lua_setfield(lua, -2, "celix");
    lua_setfield(lua, -2, "version");
    lua_setfield(lua, -2, "celix");
    lua_pushlightuserdata(lua, p);
    lua_pushcclosure(lua, api_print, 1);
    lua_setglobal(lua, "print");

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
    if (type == LUA_TSTRING) *out = api_str(lua, -1);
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

// Registers the triggers (`cmd`, `keys`, `ft`, `event`) of `plugin` from its
// entry table at stack index `at`.
static void register_entry_triggers(lua_State *lua, Plugins *p, Plugin *plugin, const char *label,
                                    int at) {
    Arena *perm = p->perm;
    Str doc;
    const char *refusal = "";
    isize i, count;
    int top = lua_gettop(lua);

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
        if (well_formed) command = api_str(lua, type == LUA_TSTRING ? top + 2 : top + 3);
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
        mode = api_str(lua, top + 3);
        keys = api_str(lua, top + 4);
        command = api_str(lua, top + 5);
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
        api_must(lua, strbuf_appendf(&line, "%.*s %.*s -> %.*s", (int)mode.len,
                                     (const char *)mode.ptr, (int)keys.len, (const char *)keys.ptr,
                                     (int)command.len, (const char *)command.ptr));
        key.binding = strbuf_str(&line);
        if (doc.len > 0) {
            strbuf_init(&line, perm);
            api_must(lua, strbuf_appendf(&line, "%.*s %.*s +desc -> %.*s", (int)mode.len,
                                         (const char *)mode.ptr, (int)keys.len,
                                         (const char *)keys.ptr, (int)doc.len,
                                         (const char *)doc.ptr));
            key.description = strbuf_str(&line);
        }
        st = bind_key(p, &key, &err);
        if (st != CX_OK) {
            problem(p, "%s: key '%.*s': %s", label, (int)keys.len, (const char *)keys.ptr,
                    err.msg[0] ? err.msg : status_name(st));
        } else {
            api_must(lua, ARRAY_PUSH(perm, &p->keys, &key));
        }
        lua_settop(lua, top + 1);
    }
    lua_settop(lua, top);

    // ft = "lua" | { "lua", "c" }
    count = list_field(lua, p, label, at, "ft");
    plugin->file_types = ARENA_ARRAY(perm, Str, count + 1);
    if (!plugin->file_types) api_error(lua, "celix: %s", status_name(CX_ERR_OOM));
    for (i = 1; i <= count; i++) {
        if (lua_rawgeti(lua, -1, (lua_Integer)i) == LUA_TSTRING) {
            api_must(lua, str_copy(perm, api_str(lua, -1),
                                   &plugin->file_types[plugin->file_type_count]));
            plugin->file_type_count++;
            plugin->lazy = true;
        } else {
            problem(p, "%s: an item of ft is a language's name", label);
        }
        lua_pop(lua, 1);
    }
    lua_settop(lua, top);

    // event = "name" | { "name", ... }
    count = list_field(lua, p, label, at, "event");
    for (i = 1; i <= count; i++) {
        int event = 0;
        if (lua_rawgeti(lua, -1, (lua_Integer)i) == LUA_TSTRING) {
            while (PLUGINS_EVENT_NAMES[event] &&
                   strcmp(PLUGINS_EVENT_NAMES[event], lua_tostring(lua, -1)) != 0) {
                event++;
            }
        }
        if (!PLUGINS_EVENT_NAMES[event] || lua_type(lua, -1) != LUA_TSTRING) {
            problem(p, "%s: unknown event name", label);
        } else {
            plugin->events |= 1U << (u32)event;
            plugin->lazy = true;
        }
        lua_pop(lua, 1);
    }
    lua_settop(lua, top);
}

static int body_activate_installed(lua_State *lua) {
    const LoadPlugin *lp = lua_touserdata(lua, 1);
    char label[96];
    usize flen = lp->plugin->file.len > 0 ? (usize)lp->plugin->file.len : 0;
    usize nlen = strlen(lp->plugin->name);
    if (flen > 48) flen = 48;
    if (nlen > 32) nlen = 32;
    memcpy(label, "plugins/", 8);
    if (flen > 0) memcpy(label + 8, lp->plugin->file.ptr, flen);
    memcpy(label + 8 + flen, ": ", 2);
    if (nlen > 0) memcpy(label + 10 + flen, lp->plugin->name, nlen);
    label[10 + flen + nlen] = '\0';
    lua_rawgeti(lua, LUA_REGISTRYINDEX, lp->plugin->entry);
    if (lua_istable(lua, -1)) register_entry_triggers(lua, lp->p, lp->plugin, label, lua_gettop(lua));
    return 0;
}

void plugins_activate_installed(Plugins *p, Plugin *plugin) {
    LoadPlugin lp = {p, plugin};
    Err err = {0};
    Status st;
    if (!p || !plugin || !p->interp.lua || plugin->state != PLUGIN_MISSING) return;
    plugin->state = PLUGIN_WAITING;
    plugin->reason[0] = '\0';
    st = enter(p, NULL, plugin->name, "activate", body_activate_installed, &lp, &err);
    if (st != CX_OK) {
        problem(p, "%s: %s", plugin->name, err.msg);
        return;
    }
    if (!plugin->lazy) {
        Status loaded = load(p, plugin);
        (void)loaded;
    }
}

// Reads the entry at stack index `at`, the `number`th of its file's list (0
// for a file's only entry): records the plugin and registers its triggers.
// What is wrong with it is a problem recorded; an entry that cannot name a
// plugin is passed over whole.
static void read_entry(lua_State *lua, const ReadFile *file, int at, isize number) {
    Plugins *p = file->p;
    Arena *perm = p->perm;
    Plugin *plugin;
    Str source = {0}, rev = {0}, name = {0}, module = {0};
    char label[96];
    char *text;
    bool has_setup, usable, enabled;
    lua_Integer api = PLUGINS_API_VERSION;
    isize i;
    int top = lua_gettop(lua), enabled_type;

    snprintf(label, sizeof label, "%.60s: entry %d", file->chunk + 1,
             (int)(number > 0 ? number : 1));
    if (lua_rawgeti(lua, at, 1) == LUA_TSTRING) source = api_str(lua, -1);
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
    if (usable && lua_getfield(lua, at, "api") != LUA_TNIL) {
        int ok = 0;
        api = lua_tointegerx(lua, -1, &ok);
        if (!ok || api < 0 || api > INT32_MAX) {
            problem(p, "%s: api is the version of the API it was written for, a number", label);
            usable = false;
        }
    }
    enabled_type = lua_getfield(lua, at, "enabled");
    if (usable && enabled_type != LUA_TNIL && enabled_type != LUA_TBOOLEAN) {
        problem(p, "%s: enabled is true or false", label);
        usable = false;
    }
    enabled = enabled_type != LUA_TBOOLEAN || lua_toboolean(lua, -1);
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
    if (!plugin) api_error(lua, "celix: %s", status_name(CX_ERR_OOM));
    api_must(lua, str_to_cstr(perm, name, &text));
    plugin->name = text;
    api_must(lua, str_to_cstr(perm, module, &text));
    plugin->module = text;
    api_must(lua, str_copy(perm, file->name, &plugin->file));
    api_must(lua, str_copy(perm, source, &plugin->source));
    api_must(lua, str_copy(perm, rev, &plugin->rev));
    if (source.len > 0 && p->paths.installed.len > 0) {
        api_must(lua, path_join(perm, p->paths.installed, name, &plugin->dir));
    }
    lua_pushvalue(lua, at);
    plugin->entry = luaL_ref(lua, LUA_REGISTRYINDEX);
    plugin->api = (i32)api;
    api_must(lua, ARRAY_PUSH(perm, &p->list, &plugin));
    lua_settop(lua, top);
    if (!enabled) {
        plugin->state = PLUGIN_DISABLED;
        snprintf(plugin->reason, sizeof plugin->reason, "its entry says enabled = false");
        return;
    }
    if (source.len > 0 && (plugin->dir.len == 0 || !dir_exists(p->ed->scratch, plugin->dir))) {
        plugin->state = PLUGIN_MISSING;
        snprintf(plugin->reason, sizeof plugin->reason, "its code is not installed");
        log_write(&p->log, LOG_ERROR, "%s: not installed: there is no '%.*s'", plugin->name,
                  (int)plugin->dir.len, (const char *)plugin->dir.ptr);
        editor_message(p->ed, true, "Plugin %s is not installed: there is no '%.*s'", plugin->name,
                       (int)plugin->dir.len, (const char *)plugin->dir.ptr);
        return;
    }

    register_entry_triggers(lua, p, plugin, label, at);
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
    p->picker_ref = LUA_NOREF;
    p->prompt_ref = LUA_NOREF;
    p->menu_ref = LUA_NOREF;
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
        if (st == CX_OK) {
            Status reg = command_register(ed, perm, S("plugin-tasks"),
                                          S("List active plugin tasks"), plugins_cmd_tasks, p);
            if (reg != CX_OK && reg != CX_ERR_EXISTS) {
                st = ERR(err, reg, "cannot register plugin-tasks");
            }
        }
        if (st == CX_OK) {
            Status reg = command_register(ed, perm, S("plugin-install"),
                                          S("Install pinned git plugins"), plugins_cmd_install, p);
            if (reg != CX_OK && reg != CX_ERR_EXISTS) {
                st = ERR(err, reg, "cannot register plugin-install");
            }
        }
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
    // The buffers open already are opened as far as the plugins know: now.
    editor_listen(ed, true);
    p->mode = ed->mode;
    p->last_sel_buffer = ed->buffer->id;
    p->last_sel_changes = ed->doc->selection_changes;
    for (i = 0; i < ed->buffer_count; i++) {
        EditorEvent event = {.kind = EDITOR_EVENT_BUFFER_OPENED, .buffer = ed->buffers[i]->id};
        ed->buffers[i]->doc.dirty_for_events = false;
        ed->buffers[i]->doc.dirty_from = 0;
        ed->buffers[i]->doc.dirty_to = 0;
        editor_raise(ed, event);
        event.kind = EDITOR_EVENT_FILE_TYPE;
        if (ed->buffers[i]->doc.syntax.language) editor_raise(ed, event);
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
    if (p->install) plugin_install_destroy(p->install);
    if (p->interp.lua) {
        Status removed = command_unregister(p->ed, S("plugin-tasks"));
        (void)removed;
        removed = command_unregister(p->ed, S("plugin-install"));
        (void)removed;
        api_drop(p, NULL);
        editor_listen(p->ed, false);
        interp_destroy(&p->interp);
        p->ed->plugin_log_path = (Str){0};
    }
    if (p->temp_arena.base) arena_destroy(&p->temp_arena);
    memset(p, 0, sizeof *p);
}

// Body: calls a handler with the event's table.
static int body_run_handler(lua_State *lua) {
    const RunHandler *run = lua_touserdata(lua, 1);
    const EditorEvent *event = run->event;
    lua_rawgeti(lua, LUA_REGISTRYINDEX, run->function);
    lua_createtable(lua, 0, 4);
    lua_pushstring(lua, PLUGINS_EVENT_NAMES[event->kind]);
    lua_setfield(lua, -2, "event");
    if (event->kind == EDITOR_EVENT_MODE_CHANGED) {
        lua_pushstring(lua, MODE_NAMES[event->mode]);
        lua_setfield(lua, -2, "mode");
        lua_pushstring(lua, MODE_NAMES[event->from]);
        lua_setfield(lua, -2, "from");
    } else if (event->kind == EDITOR_EVENT_FOCUS_GAINED ||
               event->kind == EDITOR_EVENT_FOCUS_LOST ||
               event->kind == EDITOR_EVENT_BEFORE_QUIT) {
        // No extra fields.
    } else {
        const Buffer *b = editor_buffer_by_id(run->p->ed, event->buffer);
        api_push_buffer(lua, event->buffer);
        lua_setfield(lua, -2, "buffer");
        if (event->kind == EDITOR_EVENT_FILE_TYPE && b && b->doc.syntax.language) {
            lua_pushstring(lua, b->doc.syntax.language->name);
            lua_setfield(lua, -2, "language");
        } else if (event->kind == EDITOR_EVENT_BUFFER_CHANGED && b) {
            isize from = event->range_from;
            isize to = event->range_to;
            if (from < 0) from = 0;
            if (from > b->doc.text.len) from = b->doc.text.len;
            if (to < from) to = from;
            if (to > b->doc.text.len) to = b->doc.text.len;
            api_push_position(lua, b->doc.text, from);
            lua_setfield(lua, -2, "from");
            api_push_position(lua, b->doc.text, to);
            lua_setfield(lua, -2, "to");
        } else if (event->kind == EDITOR_EVENT_LSP_ATTACHED) {
            lua_pushstring(lua, event->detail);
            lua_setfield(lua, -2, "server");
        }
    }
    lua_call(lua, 1, 0);
    return 0;
}

// Hands the editor's events, oldest first and at most
// PLUGINS_EVENTS_PER_TICK of them, to the plugins: loads those whose `event`
// waits for one, then runs each handler of it, in the order added, of the
// plugins that are loaded. Returns whether any handler ran.
static bool deliver_events(Plugins *p) {
    EditorEvent event;
    isize delivered = 0, i;
    bool ran = false;

    if (p->ed->mode != p->mode) {
        editor_raise(p->ed,
                     (EditorEvent){.kind = EDITOR_EVENT_MODE_CHANGED,
                                   .mode = p->ed->mode,
                                   .from = p->mode});
        p->mode = p->ed->mode;
    }
    for (i = 0; i < p->ed->buffer_count; i++) {
        Buffer *b = p->ed->buffers[i];
        if (!b->doc.dirty_for_events) continue;
        isize from = b->doc.dirty_from;
        isize to = b->doc.dirty_to;
        if (from < 0) from = 0;
        if (from > b->doc.text.len) from = b->doc.text.len;
        if (to < from) to = from;
        if (to > b->doc.text.len) to = b->doc.text.len;
        b->doc.dirty_for_events = false;
        b->doc.dirty_from = 0;
        b->doc.dirty_to = 0;
        editor_raise(p->ed, (EditorEvent){.kind = EDITOR_EVENT_BUFFER_CHANGED,
                                          .buffer = b->id,
                                          .range_from = from,
                                          .range_to = to});
    }
    if (p->ed->buffer->id != p->last_sel_buffer ||
        p->ed->doc->selection_changes != p->last_sel_changes) {
        p->last_sel_buffer = p->ed->buffer->id;
        p->last_sel_changes = p->ed->doc->selection_changes;
        editor_raise(p->ed, (EditorEvent){.kind = EDITOR_EVENT_SELECTION_CHANGED,
                                          .buffer = p->ed->buffer->id});
    }
    while (delivered < PLUGINS_EVENTS_PER_TICK && editor_take_event(p->ed, &event)) {
        delivered++;
        for (i = 0; i < p->list.len; i++) {
            Plugin *plugin = p->list.items[i];
            if (plugin->state == PLUGIN_WAITING && (plugin->events & (1U << (u32)event.kind))) {
                // A failure is the plugin's, and load has said it.
                Status loaded = load(p, plugin);
                (void)loaded;
            }
        }
        // A handler may add handlers: the list may grow, and move, meanwhile.
        for (i = 0; i < p->handlers.len; i++) {
            PluginHandler handler = p->handlers.items[i];
            RunHandler run = {p, handler.function, &event};
            Err err = {0};
            char what[64];
            Status st;
            if (handler.event != event.kind || handler.plugin->state != PLUGIN_LOADED) continue;
            snprintf(what, sizeof what, "%s handler", PLUGINS_EVENT_NAMES[event.kind]);
            st = enter(p, handler.plugin, handler.plugin->name, what, body_run_handler, &run, &err);
            if (st != CX_OK && handler.plugin->state == PLUGIN_LOADED) {
                editor_message(p->ed, true, "%s: %s", handler.plugin->name, err.msg);
            }
            ran = true;
        }
    }
    if (p->ed->events.lost > p->events_lost) {
        log_write(&p->log, LOG_WARN, "%d events were lost: more than %d came between two keys",
                  (int)(p->ed->events.lost - p->events_lost), EDITOR_EVENTS_MAX);
        p->events_lost = p->ed->events.lost;
    }
    return ran;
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
    if (api_async_tick(p)) changed = true;
    if (deliver_events(p)) changed = true;
    flush_log(p);
    return changed || p->ed->messages_said != said;
}

void plugins_before_quit(Plugins *p) {
    if (!p->interp.lua || p->quit_notified) return;
    p->quit_notified = true;
    deliver_events(p);
    editor_raise(p->ed, (EditorEvent){.kind = EDITOR_EVENT_BEFORE_QUIT});
    deliver_events(p);
    flush_log(p);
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
        [PLUGIN_DISABLED] = "disabled",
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
        if (plugin->api != PLUGINS_API_VERSION) {
            TRY(strbuf_appendf(out, "  %-20s WRITTEN FOR API %d; this is API %d\n", plugin->name,
                               (int)plugin->api, PLUGINS_API_VERSION));
        }
    }
    if (p->problems > 0) {
        TRY(strbuf_appendf(out, "  problems  %d, the first: %s\n", (int)p->problems,
                           p->first_problem));
    }
    for (i = 0; i < command_id_count(p->ed); i++) {
        CommandInfo info = command_info(p->ed, i);
        if (info.replaced) TRY(strbuf_appendf(out, "  replaces  the command %s\n", info.name));
    }
    for (i = 0; i < p->commands.len; i++) {
        isize typed = typed_command_find(str_from_cstr(p->commands.items[i]->name));
        if (typed >= 0) {
            TRY(strbuf_appendf(out, "  replaces  the typed command :%s\n",
                               typed_command_at(typed)->name));
        }
    }
    return strbuf_appendf(out, "  memory    %.1f KiB held, %.1f KiB at most, of %d MiB allowed\n",
                          (double)p->interp.heap.used / 1024.0,
                          (double)p->interp.heap.peak / 1024.0,
                          (int)(p->interp.heap.limit >> 20));
}
