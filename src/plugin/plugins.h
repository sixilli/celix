// Plugins: the Lua plugins of a session, from the files of a `plugins`
// directory beside the configuration file. With no such directory nothing
// here is started: no interpreter, no log, no memory.
//
// Each `.lua` file of the directory is run once, in name order, after the
// first frame, and returns one entry or a list of entries. An entry is a
// table that names a plugin and says when its code loads:
//
//   return {
//       "https://example.org/someone/tree.celix",  -- where its code comes from
//       rev = "9ab2...",                           -- the commit; needed with an address
//       name = "tree",          -- default: the address's last part, without ".git";
//                               -- or the file's name, for a file's only entry
//       main = "tree",          -- the module to require; default: the name
//                               -- without a ".celix" or ".lua" ending
//       opts = { ... },         -- handed to setup
//       setup = function(opts) ... end,
//       cmd = { "tree_toggle", { "tree_reveal", doc = "Reveal file in tree" } },
//       keys = { { "normal", "space e", "tree_toggle", doc = "File tree" } },
//       ft = { "lua", "c" },
//       event = "buffer_opened",
//       api = 0,                -- the API version it was written for
//       enabled = false,        -- read and listed, and nothing else; default true
//   }
//
// With no address the entry is the user's own code and must have `setup`.
// With one, the code is looked for in `<installed>/<name>` and nothing is
// fetched: a plugin not there is reported and passed over.
//
// Loading a plugin is calling the entry's `setup(opts)` if it has one;
// otherwise requiring `main` and, if that gives a table with a `setup`
// function, calling it with `opts` (an empty table if there are none).
// `require` finds a module in `lua/` beside the `plugins` directory (the
// user's own modules) and in `lua/` of each plugin that is loaded or being
// loaded, as `a/b.lua` or `a/b/init.lua` for "a.b".
//
// Triggers. Reading an entry registers each command of `cmd`, and each
// command a key of `keys` names that does not exist, as a command that
// loads the plugin and then runs what the plugin registered under that
// name; and binds the keys, as `:bind` would (they are bound again after
// the configuration is reloaded). `ft` loads the plugin when the document
// being edited is in one of those languages (plugins_tick). `event` loads
// it at the first of those events, which its handlers then receive. An
// entry with none of these loads when all the files have been read. An
// entry whose `api` is not PLUGINS_API_VERSION loads all the same and is
// named in the report. An entry with `enabled = false` is listed and
// nothing else: no command, key or trigger of it is registered.
//
// What a plugin can call is `require("celix")`; docs/PLUGINS.md is the
// reference. Here, what it is built on:
//   cx.command(name, { doc = "...", nargs = ... }, function(ctx) ... end)
//       adds a command, or takes over one this plugin's entry announced. It
//       can be typed after ":" (editor/command.h: it takes the place of a
//       typed or built-in command of its name, which the report names).
//       `ctx.count` is the count typed, 0 for none; `ctx.line` what was
//       typed after the name, trimmed; `ctx.args` that, split at spaces
//       (no quoting). `nargs` is how many `args` it takes: a number, "?"
//       (0 or 1), "*" (any; the default) or "+" (1 or more); the wrong
//       number is refused with a message, the function not called. Only
//       inside a plugin's code: the command belongs to the plugin running.
//   cx.on(event, function(ev) ... end)
//       `event` is one of PLUGINS_EVENT_NAMES. Handlers run from
//       plugins_tick, after the key, in the order the events happened and,
//       for one event, in the order they were added; an event raised while
//       a handler runs waits its turn. One that fails is as a command that
//       fails: said, and counted against the plugin as PL2 counts.
//   cx.buffer, cx.marks, cx.status: buffers, marks and status segments
//       (plugin/api_internal.h). A buffer is a handle that holds the
//       buffer's id, looked up at each call: one whose buffer is closed
//       raises an error.
//   cx.keys.bind(mode, keys, command [, doc]), cx.keys.group(mode, keys, name)
//       as `:bind`; bound again after the configuration is reloaded.
//   cx.notify(text [, "info" | "warn" | "error"])   says it on the message line
//   print(...)         writes to the plugin log, not to the terminal
//   cx.version.api     the API's version, 0 until there is a release
//   cx.version.celix   the editor's
//
// A plugin switched off has its marks cleared and its status segments
// removed; its commands say that it is off, and its handlers no longer run.
//
// Failure. Every run of Lua code is an interp_call (plugin/interp.h). A
// file that fails, and an entry that is wrong, are counted as problems and
// the rest are read. A plugin whose load fails is switched off for the
// session; so is one stopped PLUGINS_STRIKES times by the hard allowance or
// the memory cap. Each is said once, in a message that names it, and its
// commands then say that it is switched off. Other errors fail the
// command that ran, with a message. Everything is in the plugin log, which
// is written as it happens and is put aside as `<log>.old` when it passes
// PLUGINS_LOG_MAX.
//
// Main thread only.
#ifndef CELIX_PLUGIN_PLUGINS_H
#define CELIX_PLUGIN_PLUGINS_H

#include "base/base.h"
#include "core/log.h"
#include "core/strbuf.h"
#include "editor/editor.h"
#include "mem/arena.h"
#include "plugin/interp.h"

#define PLUGINS_STRIKES 3
#define PLUGINS_LOG_MAX MB(1)
#define PLUGINS_API_VERSION 0
// The most events handed to handlers by one plugins_tick: handlers that
// raise events for each other go on at the next.
#define PLUGINS_EVENTS_PER_TICK 256

// The names of the events, by EditorEventKind, and NULL after the last.
extern const char *const PLUGINS_EVENT_NAMES[EDITOR_EVENT_KIND_COUNT + 1];

typedef enum PluginState {
    PLUGIN_WAITING, // read; its code runs at its first trigger
    PLUGIN_LOADING,
    PLUGIN_LOADED,
    PLUGIN_MISSING, // its code is not on disk
    PLUGIN_FAILED,  // its load raised an error: switched off
    PLUGIN_OFF,     // stopped too often: switched off
    PLUGIN_DISABLED // its entry says `enabled = false`
} PluginState;

typedef struct Plugin {
    const char *name;
    Str file;           // the file of the plugins directory its entry is in, without the directory
    Str source;         // its address; empty for the user's own code
    Str rev;
    Str dir;            // where its code is looked for; empty for the user's own code
    const char *module; // what loading it requires, unless the entry has `setup`
    PluginState state;
    char reason[200]; // why it is missing, failed or off
    i32 entry;        // the entry's table, as a reference in Lua's registry
    Str *file_types;  // `ft`
    isize file_type_count;
    bool lazy;      // it has a trigger
    bool told_slow; // the soft allowance was reported for it
    i32 strikes;    // times the hard allowance or the memory cap stopped it
    u64 load_ns;    // how long loading took
    u32 events;     // its entry's `event`: bit (1 << EditorEventKind) for each
    i32 api;        // its entry's `api`; PLUGINS_API_VERSION if it gives none
    bool set_topline; // true if this plugin has set custom top-line spans
} Plugin;

// A command of a plugin: announced by its entry, registered by its code, or
// both.
typedef struct PluginCommand {
    struct Plugins *plugins;
    Plugin *plugin;
    const char *name;
    i32 function; // the Lua function, as a reference in the registry; none until the code gives it
    i32 nargs_min; // how many arguments it takes typed
    i32 nargs_max; // -1 for no limit
} PluginCommand;

// A function a plugin gave cx.on.
typedef struct PluginHandler {
    Plugin *plugin;
    EditorEventKind event;
    i32 function; // as a reference in the registry
} PluginHandler;

// A namespace of marks a plugin asked for by name (cx.marks.namespace).
typedef struct PluginNamespace {
    const Plugin *plugin;
    const char *name;
    i32 ns;
} PluginNamespace;

// A status segment a plugin registered by setting it.
typedef struct PluginSegment {
    const Plugin *plugin;
    const char *name;
    bool per_buffer;
} PluginSegment;

// A diagnostic source namespace a plugin asked for by name (cx.diagnostics.namespace).
typedef struct PluginDiagNamespace {
    const Plugin *plugin;
    const char *name;
    i32 owner;
} PluginDiagNamespace;

// A key of an entry, as the lines `:bind` takes.
typedef struct PluginKey {
    const Plugin *plugin;
    Str binding;     // "<mode> <keys> -> <command>"
    Str description; // "<mode> <keys> +desc -> <doc>"; empty if the key has no doc
} PluginKey;

// Where things are. Each may be empty: no directory to read, nothing
// installed, no log.
typedef struct PluginsPaths {
    Str plugins;   // the directory of entry files
    Str installed; // the directory that has a directory for each plugin with an address
    Str log;       // the plugin log
} PluginsPaths;

typedef struct PluginTimer PluginTimer;
typedef struct PluginTask PluginTask;
typedef struct PluginProcess PluginProcess;
typedef struct PluginWindow PluginWindow;
typedef struct PluginLspReq PluginLspReq;
typedef struct PluginInstall PluginInstall;

typedef struct Plugins {
    Editor *ed;
    Arena *perm;
    PluginsPaths paths;
    Str user_modules; // `lua/` beside the plugins directory
    Interp interp;    // `interp.lua` is NULL unless the plugins directory was there
    struct {
        Plugin **items;
        isize len;
        isize cap;
    } list; // in the order read
    struct {
        PluginCommand **items;
        isize len;
        isize cap;
    } commands;
    struct {
        PluginKey *items;
        isize len;
        isize cap;
    } keys; // of the entries, and bound by cx.keys
    struct {
        PluginHandler *items;
        isize len;
        isize cap;
    } handlers;
    struct {
        PluginNamespace *items;
        isize len;
        isize cap;
    } namespaces;
    struct {
        PluginSegment *items;
        isize len;
        isize cap;
    } segments;
    Mode mode;                // the editor's when plugins_tick last looked
    i32 last_sel_buffer;      // active buffer id when selection was last checked
    u64 last_sel_changes;     // its selection_changes when last checked
    bool quit_notified;       // EDITOR_EVENT_BEFORE_QUIT was delivered
    Arena temp_arena;         // lazily reserved scratch for Lua C API calls
    struct {
        PluginTimer **items;
        isize len;
        isize cap;
    } timers;
    struct {
        PluginTask **items;
        isize len;
        isize cap;
    } tasks;
    struct {
        PluginProcess **items;
        isize len;
        isize cap;
    } processes;
    struct {
        PluginWindow **items;
        isize len;
        isize cap;
    } windows;
    struct {
        PluginDiagNamespace *items;
        isize len;
        isize cap;
    } diag_namespaces;
    struct {
        PluginLspReq **items;
        isize len;
        isize cap;
    } lsp_requests;
    PluginInstall *install;
    i32 next_timer_id;
    i32 next_task_id;
    i32 next_window_id;
    char picker_title[64];
    i32 picker_ref;           // LUA_NOREF when no plugin picker is active
    u64 picker_generation;
    Plugin *picker_plugin;
    PluginTask *picker_task;
    i32 prompt_ref;           // LUA_NOREF when no plugin prompt is active
    u64 prompt_generation;
    Plugin *prompt_plugin;
    PluginTask *prompt_task;
    i32 menu_ref;             // LUA_NOREF when no plugin menu is active
    Plugin *menu_plugin;
    PluginTask *menu_task;
    isize events_lost;        // EditorEvents.lost when that was last logged
    isize files;             // entry files read
    isize problems;          // files that failed and entries that were wrong
    char first_problem[200]; // the first of them
    Log log;
    i64 log_size;            // of the log's file
    u32 config_resets;       // Editor.config_resets when the keys were last bound
    const Language *language; // of the document being edited when last looked at
} Plugins;

// Starts the plugins of a session, after its first frame: if the plugins
// directory is there, creates the interpreter, reads the entry files, and
// loads the plugins that have no trigger. `paths` NULL is the usual places:
// `plugins` beside the configuration file in use, `plugins` in the data
// directory for installed ones, `plugins.log` in the state directory.
// `perm` holds the records and must live as long as `ed`; `p` must stay
// where it is. Sets Editor.plugin_log_path.
// Fails only if the interpreter cannot be made or the directory not read,
// with the reason in `err`; then nothing is started. What is wrong with a
// file, an entry or a plugin is not a failure: it is reported as the header
// says. Pair with plugins_destroy, also after a failure.
MUST_CHECK Status plugins_start(Plugins *p, Editor *ed, Arena *perm, const PluginsPaths *paths,
                                Err *err);
// Removes the plugins' commands, marks and status segments, stops the
// editor keeping events, and closes the interpreter. Call it before
// editor_destroy. Safe on a `p` that is all zeroes.
void plugins_destroy(Plugins *p);

// To be called after every key and whenever the editor has changed by
// itself: loads the plugins whose `ft` names the language of the document
// being edited, binds the entries' keys again if the configuration was
// reloaded, raises EDITOR_EVENT_MODE_CHANGED if the mode is not the one it
// saw last, and hands the events the editor has kept to the handlers (and
// to the plugins whose `event` waits for one). Returns whether a frame
// should show what that did: something was said or a handler ran.
bool plugins_tick(Plugins *p);

// Hands EDITOR_EVENT_BEFORE_QUIT to handlers once, if the interpreter is up.
void plugins_before_quit(Plugins *p);

// Loads every plugin that still waits for its trigger, so that a report can
// say which of them fail (`celix --health`).
void plugins_load_all(Plugins *p);

// Appends, for a person, where plugins are looked for and how each one
// stands: a few lines for `celix --health`.
MUST_CHECK Status plugins_report(const Plugins *p, StrBuf *out);

// Records a non-fatal problem (such as an invalid plugin option) into `p`'s
// problem counter and plugin log.
void plugins_record_problem(Plugins *p, const char *fmt, ...) PRINTF_LIKE(2, 3);

// Activates a plugin whose code was just installed (transitioning from
// PLUGIN_MISSING to PLUGIN_WAITING and registering its triggers or loading it).
void plugins_activate_installed(Plugins *p, Plugin *plugin);

#endif
