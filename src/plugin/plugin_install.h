// Plugin install: fetching a plugin's pinned commit with git into its
// installed directory, on demand.
//
// Nothing is ever fetched unasked: this runs only when the user invokes
// `:plugin-install` or `celix --plugin install`. Each plugin is fetched with
// git spawned via argument arrays (never through a shell), trying a shallow
// fetch of the pinned commit first and falling back to a full fetch when the
// repository rejects unadvertised commits.
#ifndef CELIX_PLUGIN_PLUGIN_INSTALL_H
#define CELIX_PLUGIN_PLUGIN_INSTALL_H

#include "base/base.h"
#include "core/last_line.h"
#include "mem/arena.h"
#include "platform/loop.h"
#include "platform/process.h"
#include "plugin/plugins.h"

// Called once for each plugin in the batch when its install finishes.
// `st` is CX_OK on success; `message` describes what happened or why it
// failed and is valid until the next plugin starts or the install ends.
typedef void (*PluginInstallDoneFn)(void *user, Plugin *plugin, Status st, const char *message);

// One install batch at a time. Zero before first use.
typedef struct PluginInstall {
    Loop *loop;
    Plugins *plugins;
    Plugin **todo;
    isize count;
    isize at;
    isize installed;
    isize failed;
    PluginInstallDoneFn on_each;
    void (*on_all_done)(void *user, isize installed, isize failed);
    void *user;
    int phase;
    bool running;
    bool used_fallback;
    Process *process;
    const char *doing;
    Arena arena;
    Str git;
    Str current_dir;
    LastLine last_line;
    char message[400];
} PluginInstall;

// Starts installing `todo[0..count)` one after another on `loop`.
// `todo` is copied into `pi`'s arena, so the caller's array need not outlive
// the call. Each plugin's completion is reported to `on_each`, and when the
// whole batch finishes `on_all_done` is called (both may be NULL, and both
// may fire before this returns if nothing needed to spawn git).
// Returns CX_ERR_BUSY if an install is already running, or CX_ERR_OOM if
// memory cannot be reserved (in which case neither callback is called).
MUST_CHECK Status plugin_install_start(
    PluginInstall *pi, Loop *loop, Plugins *plugins, Plugin **todo, isize count,
    PluginInstallDoneFn on_each,
    void (*on_all_done)(void *user, isize installed, isize failed), void *user);

// Cancels any running git process and releases `pi`'s arena. Safe on a
// zeroed PluginInstall.
void plugin_install_destroy(PluginInstall *pi);

// The `:plugin-install [name...]` registered command.
MUST_CHECK Status plugins_cmd_install(const CommandContext *cc, void *user);

#endif
