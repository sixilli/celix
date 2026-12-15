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
// being edited is in one of those languages (plugins_tick). An entry with
// none of these loads when all the files have been read. `event` is read
// and checked, and such an entry loads with those that have no trigger:
// there are no events yet.
//
// What a plugin can call is `require("celix")`:
//   cx.command(name, { doc = "..." }, function(ctx) ... end)
//       adds a command, or takes over one this plugin's entry announced;
//       `ctx.count` is the count typed, 0 for none. Only inside a plugin's
//       code: the command belongs to the plugin that is running.
//   cx.notify(text [, "info" | "warn" | "error"])   says it on the message line
//   cx.version.api     the API's version, 0 until there is a release
//   cx.version.celix   the editor's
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

typedef enum PluginState {
    PLUGIN_WAITING, // read; its code runs at its first trigger
    PLUGIN_LOADING,
    PLUGIN_LOADED,
    PLUGIN_MISSING, // its code is not on disk
    PLUGIN_FAILED,  // its load raised an error: switched off
    PLUGIN_OFF      // stopped too often: switched off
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
} Plugin;

// A command of a plugin: announced by its entry, registered by its code, or
// both.
typedef struct PluginCommand {
    struct Plugins *plugins;
    Plugin *plugin;
    const char *name;
    i32 function; // the Lua function, as a reference in the registry; none until the code gives it
} PluginCommand;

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
    } keys;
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
// Removes the plugins' commands and closes the interpreter. Call it before
// editor_destroy. Safe on a `p` that is all zeroes.
void plugins_destroy(Plugins *p);

// To be called after every key and whenever the editor has changed by
// itself: loads the plugins whose `ft` names the language of the document
// being edited, and binds the entries' keys again if the configuration was
// reloaded. Returns whether anything was said that a frame should show.
bool plugins_tick(Plugins *p);

// Loads every plugin that still waits for its trigger, so that a report can
// say which of them fail (`celix --health`).
void plugins_load_all(Plugins *p);

// Appends, for a person, where plugins are looked for and how each one
// stands: a few lines for `celix --health`.
MUST_CHECK Status plugins_report(const Plugins *p, StrBuf *out);

#endif
