#include "plugin/plugin_install.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "core/path.h"
#include "core/str.h"
#include "editor/command.h"
#include "platform/file.h"
#include "platform/os.h"
#include "plugin/api_internal.h"

enum {
    PHASE_START,
    PHASE_INIT,
    PHASE_FETCH_SHALLOW,
    PHASE_FETCH_FULL,
    PHASE_CHECKOUT
};

static void advance(PluginInstall *pi);

// --- Ending one plugin ------------------------------------------------------------

static void finish_one(PluginInstall *pi, Status st, const char *fmt, ...) PRINTF_LIKE(3, 4);

static void finish_one(PluginInstall *pi, Status st, const char *fmt, ...) {
    Plugin *plugin = pi->todo[pi->at];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(pi->message, sizeof pi->message, fmt, ap);
    va_end(ap);
    if (st == CX_OK) {
        pi->installed++;
    } else {
        pi->failed++;
    }
    pi->at++;
    pi->phase = PHASE_START;
    pi->used_fallback = false;
    pi->process = NULL;
    if (pi->on_each) pi->on_each(pi->user, plugin, st, pi->message);
}

// --- Running git ------------------------------------------------------------------

static void on_output(void *user, Str bytes) {
    PluginInstall *pi = user;
    last_line_feed(&pi->last_line, bytes);
}

static void on_exit(void *user, i64 exit_code, bool killed) {
    PluginInstall *pi = user;
    Plugin *plugin = pi->todo[pi->at];

    pi->process = NULL;
    if (!killed && exit_code == 0) {
        switch (pi->phase) {
        case PHASE_INIT:
            pi->phase = PHASE_FETCH_SHALLOW;
            break;
        case PHASE_FETCH_SHALLOW:
            pi->used_fallback = false;
            pi->phase = PHASE_CHECKOUT;
            break;
        case PHASE_FETCH_FULL:
            pi->phase = PHASE_CHECKOUT;
            break;
        case PHASE_CHECKOUT:
            if (pi->plugins && plugin->state == PLUGIN_MISSING) {
                plugins_activate_installed(pi->plugins, plugin);
            }
            finish_one(pi, CX_OK, "installed (%.*s)", (int)plugin->rev.len,
                       (const char *)plugin->rev.ptr);
            break;
        default:
            ASSERT(false);
            break;
        }
        advance(pi);
        return;
    }

    // Some local repositories and older servers reject fetching an
    // unadvertised commit with --depth=1; fall back to a full fetch.
    if (!killed && pi->phase == PHASE_FETCH_SHALLOW) {
        pi->used_fallback = true;
        pi->phase = PHASE_FETCH_FULL;
        advance(pi);
        return;
    }

    {
        const char *why = last_line_diagnostic(&pi->last_line);
        finish_one(pi, CX_ERR_IO, "%s failed: %s", pi->doing,
                   why[0] ? why : "it did not say why");
    }
    advance(pi);
}

// Spawns git in `pi->current_dir`. Returns true if the process started and
// `advance` should wait for `on_exit`; false if spawning failed and
// `finish_one` has moved on to the next plugin.
static bool run(PluginInstall *pi, const char *doing, const Str *args, isize count) {
    ProcessOptions options = {0};
    Err err = {0};
    Status st;

    pi->doing = doing;
    pi->last_line = (LastLine){0};
    options.args = args;
    options.arg_count = count;
    options.cwd = pi->current_dir;
    options.on_stdout = on_output;
    options.on_stderr = on_output;
    options.on_exit = on_exit;
    options.user = pi;
    st = process_spawn(pi->loop, &pi->arena, &options, &pi->process, &err);
    if (st != CX_OK) {
        finish_one(pi, st, "%s", err.msg[0] ? err.msg : status_name(st));
        return false;
    }
    return true;
}

// True if `<dir>/.git/HEAD` already exists and its trimmed content equals `rev`.
static bool already_at_rev(PluginInstall *pi, Str dir, Str rev) {
    ArenaMark mark = arena_mark(&pi->arena);
    Str path, head;
    bool same = false;
    if (path_join(&pi->arena, dir, S(".git/HEAD"), &path) == CX_OK &&
        file_exists(&pi->arena, path) &&
        file_read_all(&pi->arena, path, (isize)KB(4), &head, NULL) == CX_OK) {
        while (head.len > 0 && head.ptr[head.len - 1] <= ' ') head.len--;
        same = rev.len > 0 && str_eq(head, rev);
    }
    arena_rewind(mark);
    return same;
}

// Prepares the current plugin and either completes it synchronously, advances
// directly to PHASE_FETCH_SHALLOW, or spawns `git init`. Returns true if an
// async process is now running.
static bool start_current(PluginInstall *pi) {
    Plugin *plugin = pi->todo[pi->at];
    Str parent, git_dir;
    Status st;

    pi->used_fallback = false;
    pi->current_dir = (Str){0};
    if (plugin->source.len == 0) {
        finish_one(pi, CX_ERR_INVALID_ARG, "no git source");
        return false;
    }
    if (plugin->rev.len == 0) {
        finish_one(pi, CX_ERR_INVALID_ARG, "no rev pinned");
        return false;
    }
    if (plugin->dir.len == 0) {
        finish_one(pi, CX_ERR_INVALID_ARG, "no install directory");
        return false;
    }
    st = os_full_path(&pi->arena, plugin->dir, &pi->current_dir);
    if (st != CX_OK) {
        finish_one(pi, st, "cannot resolve install path: %s", status_name(st));
        return false;
    }
    if (already_at_rev(pi, pi->current_dir, plugin->rev)) {
        if (pi->plugins && plugin->state == PLUGIN_MISSING) {
            plugins_activate_installed(pi->plugins, plugin);
        }
        finish_one(pi, CX_OK, "already at %.*s", (int)plugin->rev.len,
                   (const char *)plugin->rev.ptr);
        return false;
    }
    parent = path_dir(pi->current_dir);
    st = parent.len > 0 ? dir_create_all(&pi->arena, parent) : CX_OK;
    if (st == CX_OK) st = dir_create_all(&pi->arena, pi->current_dir);
    if (st != CX_OK) {
        finish_one(pi, st, "cannot create directory: %s", status_name(st));
        return false;
    }
    if (pi->git.len == 0 &&
        os_find_program(&pi->arena, S("git" CX_EXE_SUFFIX), &pi->git) != CX_OK) {
        finish_one(pi, CX_ERR_NOT_FOUND, "installing plugins needs git, which is not installed");
        return false;
    }
    if (path_join(&pi->arena, pi->current_dir, S(".git"), &git_dir) != CX_OK) {
        finish_one(pi, CX_ERR_OOM, "out of memory");
        return false;
    }
    if (dir_exists(&pi->arena, git_dir)) {
        pi->phase = PHASE_FETCH_SHALLOW;
        return false;
    }
    {
        Str args[3];
        args[0] = pi->git;
        args[1] = S("init");
        args[2] = S("--quiet");
        pi->phase = PHASE_INIT;
        return run(pi, "git init", args, 3);
    }
}

static void advance(PluginInstall *pi) {
    for (;;) {
        Plugin *plugin;
        if (pi->at >= pi->count) {
            void (*on_all_done)(void *, isize, isize) = pi->on_all_done;
            void *user = pi->user;
            isize installed = pi->installed;
            isize failed = pi->failed;
            pi->running = false;
            pi->process = NULL;
            if (on_all_done) on_all_done(user, installed, failed);
            return;
        }
        plugin = pi->todo[pi->at];
        switch (pi->phase) {
        case PHASE_START:
            if (start_current(pi)) return;
            break;
        case PHASE_FETCH_SHALLOW: {
            Str args[6];
            args[0] = pi->git;
            args[1] = S("fetch");
            args[2] = S("--quiet");
            args[3] = S("--depth=1");
            args[4] = plugin->source;
            args[5] = plugin->rev;
            if (run(pi, "git fetch", args, 6)) return;
            break;
        }
        case PHASE_FETCH_FULL: {
            Str args[4];
            args[0] = pi->git;
            args[1] = S("fetch");
            args[2] = S("--quiet");
            args[3] = plugin->source;
            if (run(pi, "git fetch", args, 4)) return;
            break;
        }
        case PHASE_CHECKOUT: {
            Str args[7];
            args[0] = pi->git;
            args[1] = S("-c");
            args[2] = S("core.longpaths=true");
            args[3] = S("checkout");
            args[4] = S("--quiet");
            args[5] = S("--force");
            args[6] = pi->used_fallback ? plugin->rev : S("FETCH_HEAD");
            if (run(pi, "git checkout", args, 7)) return;
            break;
        }
        default:
            ASSERT(false);
            return;
        }
    }
}

Status plugin_install_start(PluginInstall *pi, Loop *loop, Plugins *plugins, Plugin **todo,
                            isize count, PluginInstallDoneFn on_each,
                            void (*on_all_done)(void *user, isize installed, isize failed),
                            void *user) {
    if (pi->running) return CX_ERR_BUSY;
    if (!pi->arena.base) TRY(arena_init(&pi->arena, MB(16)));
    arena_reset(&pi->arena);
    pi->todo = ARENA_ARRAY(&pi->arena, Plugin *, count + 1);
    if (!pi->todo) return CX_ERR_OOM;
    if (count > 0) memcpy(pi->todo, todo, (usize)count * sizeof *todo);
    pi->loop = loop;
    pi->plugins = plugins;
    pi->count = count;
    pi->at = 0;
    pi->installed = 0;
    pi->failed = 0;
    pi->on_each = on_each;
    pi->on_all_done = on_all_done;
    pi->user = user;
    pi->phase = PHASE_START;
    pi->running = true;
    pi->used_fallback = false;
    pi->process = NULL;
    pi->doing = NULL;
    pi->git = (Str){0};
    pi->current_dir = (Str){0};
    pi->last_line = (LastLine){0};
    pi->message[0] = 0;
    advance(pi);
    return CX_OK;
}

void plugin_install_destroy(PluginInstall *pi) {
    if (!pi) return;
    if (pi->process) process_abandon(pi->process);
    pi->process = NULL;
    pi->running = false;
    if (pi->arena.base) arena_destroy(&pi->arena);
    *pi = (PluginInstall){0};
}

// --- :plugin-install --------------------------------------------------------------

static void cmd_on_each(void *user, Plugin *plugin, Status st, const char *message) {
    Plugins *p = user;
    log_write(&p->log, st == CX_OK ? LOG_INFO : LOG_ERROR, "%s: %s", plugin->name, message);
    editor_message(p->ed, st != CX_OK, "%s: %s", plugin->name, message);
}

static void cmd_on_all_done(void *user, isize installed, isize failed) {
    Plugins *p = user;
    if (p->install && p->install->count > 1) {
        if (failed > 0) {
            editor_message(p->ed, true, "Plugins: %d installed, %d failed", (int)installed,
                           (int)failed);
        } else {
            editor_message(p->ed, false, "Plugins: %d installed", (int)installed);
        }
    }
    plugins_flush_log(p);
    editor_wake(p->ed);
}

Status plugins_cmd_install(const CommandContext *cc, void *user) {
    Plugins *p = user;
    Editor *ed = cc->ed;
    ArenaMark mark;
    Plugin **todo = NULL;
    isize count = 0, word_count = 0, at = 0, i;
    Str word;
    Status st;

    if (!ed->loop) {
        editor_message(ed, true, "Installing plugins is not available here");
        return CX_OK;
    }
    if (p->install && p->install->running) {
        editor_message(ed, true, "Plugins are already being installed: wait for them");
        return CX_OK;
    }

    mark = arena_mark(cc->scratch);
    while (str_next_word(cc->argument, &at).len > 0) word_count++;
    if (word_count > 0) {
        todo = ARENA_ARRAY(cc->scratch, Plugin *, word_count + 1);
        if (!todo) {
            arena_rewind(mark);
            return CX_ERR_OOM;
        }
        at = 0;
        while ((word = str_next_word(cc->argument, &at)).len > 0) {
            Plugin *found = NULL;
            bool dup = false;
            for (i = 0; i < p->list.len && !found; i++) {
                if (str_eq(str_from_cstr(p->list.items[i]->name), word)) {
                    found = p->list.items[i];
                }
            }
            if (!found) {
                editor_message(ed, true, "Unknown plugin '%.*s'", (int)word.len,
                               (const char *)word.ptr);
                arena_rewind(mark);
                return CX_OK;
            }
            if (found->source.len == 0) {
                editor_message(ed, true, "Plugin '%s' has no git source to install", found->name);
                arena_rewind(mark);
                return CX_OK;
            }
            for (i = 0; i < count && !dup; i++) dup = todo[i] == found;
            if (!dup) todo[count++] = found;
        }
    } else {
        todo = ARENA_ARRAY(cc->scratch, Plugin *, p->list.len + 1);
        if (!todo) {
            arena_rewind(mark);
            return CX_ERR_OOM;
        }
        for (i = 0; i < p->list.len; i++) {
            Plugin *plugin = p->list.items[i];
            if (plugin->source.len > 0 && plugin->state != PLUGIN_DISABLED) {
                todo[count++] = plugin;
            }
        }
        if (count == 0) {
            editor_message(ed, false, "No plugins with a git source to install");
            arena_rewind(mark);
            return CX_OK;
        }
    }

    if (!p->install) {
        p->install = ARENA_NEW(p->perm, PluginInstall);
        if (!p->install) {
            arena_rewind(mark);
            return CX_ERR_OOM;
        }
    }
    st = plugin_install_start(p->install, ed->loop, p, todo, count, cmd_on_each, cmd_on_all_done,
                              p);
    arena_rewind(mark);
    if (st != CX_OK) {
        editor_message(ed, true, "Cannot start plugin install: %s", status_name(st));
        return st;
    }
    if (p->install->running) {
        if (count == 1) {
            editor_message(ed, false, "Installing plugin %s...", p->install->todo[0]->name);
        } else {
            editor_message(ed, false, "Installing %d plugins...", (int)count);
        }
    }
    return CX_OK;
}
