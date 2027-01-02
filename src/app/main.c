#include <stdio.h>

#include "base/base.h"
#include "core/args.h"
#include "core/color.h"
#include "core/input.h"
#include "core/key.h"
#include "core/path.h"
#include "core/str.h"
#include "editor/disk_watch.h"
#include "editor/editor.h"
#include "editor/file_load.h"
#include "editor/config.h"
#include "editor/health.h"
#include "editor/key_reference.h"
#include "editor/language_servers.h"
#include "editor/recovery.h"
#include "mem/arena.h"
#include "platform/crash.h"
#include "platform/file.h"
#include "platform/job.h"
#include "platform/loop.h"
#include "platform/os.h"
#include "platform/shutdown.h"
#include "platform/tty.h"
#include "platform/watchdog.h"
#include "plugin/plugin_install.h"
#include "plugin/plugins.h"
#include "prof/prof.h"
#include "term/screen.h"

#ifndef CELIX_VERSION
#define CELIX_VERSION "0.0.0-dev"
#endif

// The most text that is taken from standard input.
#define STDIN_TEXT_MAX MB(256)
// How often the files no watch covers are looked at while the terminal has
// not reported focus (it may not support it, which cannot be told in
// advance), and all of them while a file was seen being written. Once a
// focus report has come, the timer does nothing but wait for a file to
// settle.
#define DISK_POLL_MS 2000
// How long the main loop may go without turning before the watchdog says
// so in the log.
#define WATCHDOG_STALL_MS 5000
// How long after the loop starts the work put off from start-up is done.
#define DEFERRED_WORK_MS 100

// The whole program hangs off this one struct.
typedef struct App {
    Arena perm;    // lives for the whole session
    Arena scratch; // reset before every key and every frame
    Args opt;
    Err err;

    LoopWarmup loop_warmup;
    Loop *loop;

    TtyState tty;
    TtyInput *input;
    InputParser parser;
    LoopTimer *escape_timer;
    LoopTimer *disk_timer; // looks at unwatched files while the terminal does not report focus
    LoopTimer *deferred_timer; // the work put off until start-up is over
    LoopTimer *undo_timer;     // writes what the undo logs lack (editor/undo_log)
    LoopTimer *wake_timer;     // draws the frame the editor asked for (on_editor_wake)
    u64 last_input_ms;
    // Ending well, from the first frame on: a request to end from outside,
    // a failed assertion (the recovery files, beside each file or in
    // `recovery_dir` for a buffer with none), a loop that stops turning.
    ShutdownWatch *shutdown;
    Recovery recovery;
    Str recovery_dir;
    bool ended_from_outside; // on_shutdown ran: the end is not the user's doing
    Watchdog *watchdog;

    // The files named on the command line: the next to open, and those that
    // could not be, the first of them with its reason.
    int next_file;
    int open_failures;
    Err first_open_failure;

    Screen screen;
    ColorLevel detected_colors; // what the environment says; `true-color` overrides it
    Editor editor;
    Plugins plugins; // started after the first frames; nothing unless there is a plugins directory
    bool editor_ready;
    bool screen_ready;
    bool first_frame_marked;
    bool screen_queried;
    Status failure; // something went wrong inside a callback
} App;

static void print_help(void) {
    puts("usage: celix [options] [+N] [file[:line[:column]]...]\n"
         "\n"
         "  +N                  start on line N of the first file\n"
         "  file:line:column    start there, when no file has the whole name\n"
         "  -                   read text from standard input (as does piping into celix\n"
         "                      with no file named); keys are then read from the terminal\n"
         "  --                  end the options: every argument after it is a file\n"
         "      --vsplit        open each file in a window of its own, side by side\n"
         "      --hsplit        open each file in a window of its own, one above the other\n"
         "\n"
         "  -h, --help          show this help\n"
         "  -V, --version       show the version\n"
         "  -c, --config FILE   use FILE as the configuration instead of the usual one;\n"
         "                      themes are still read from the usual configuration\n"
         "                      directory's themes/ and the runtime directories'\n"
         "      --edit-config   open the configuration file for editing\n"
         "      --log FILE      log to FILE instead of celix.log in the log directory\n"
         "  -v, --verbose       log more: -v what is done, -vv details for debugging\n"
         "      --health        report on optional tools and on the configuration file\n"
         "      --settings      print the settings reference, in Markdown\n"
         "      --keys          print the default keys reference, in Markdown\n"
         "      --startup-time  print a startup timing trace to stderr on exit\n"
         "\n"
         "  --grammar fetch [language...]    get the source of grammars (needs git)\n"
         "  --grammar build [language...]    build grammars that have been fetched\n"
         "                                   (needs a C compiler)\n"
         "  --grammar install [language...]  both\n"
         "                      With no language named: every one in languages.toml.\n"
         "  --plugin install [plugin...]     install plugins with a git source (needs git)\n"
         "                      With no plugin named: every enabled one with a source.");
}

// The configuration half of --health: where the file is, the theme it
// chose, and everything that is wrong with them; a problem in a theme file
// with the file's path.
static Status append_config_report(const ConfigReport *report, Str theme, StrBuf *out) {
    isize i;
    TRY(strbuf_append(out, S("configuration\n")));
    if (report->path.len == 0) {
        return strbuf_append(
            out, S("  no configuration directory could be found; using the defaults\n"));
    }
    TRY(strbuf_appendf(out, "  file     %.*s\n", (int)report->path.len,
                       (const char *)report->path.ptr));
    if (report->workspace.len > 0) {
        TRY(strbuf_appendf(out, "  workspace %.*s\n", (int)report->workspace.len,
                           (const char *)report->workspace.ptr));
    }
    if (!report->found) {
        return strbuf_append(out, S("  not present; using the defaults\n"));
    }
    TRY(strbuf_appendf(out, "  theme    %.*s\n", (int)theme.len, (const char *)theme.ptr));
    if (report->total == 0) return strbuf_append(out, S("  ok\n"));
    for (i = 0; i < report->len; i++) {
        const ConfigProblem *p = &report->items[i];
        if (p->file.len > 0) {
            TRY(strbuf_appendf(out, "  %.*s\n  ", (int)p->file.len, (const char *)p->file.ptr));
        }
        if (p->line > 0) {
            TRY(strbuf_appendf(out, "  line %-4d %.*s\n", (int)p->line, (int)p->text.len,
                               (const char *)p->text.ptr));
        } else {
            TRY(strbuf_appendf(out, "  %.*s\n", (int)p->text.len, (const char *)p->text.ptr));
        }
    }
    if (report->total > report->len) {
        TRY(strbuf_appendf(out, "  ... and %d more\n", (int)(report->total - report->len)));
    }
    return CX_OK;
}

// Appends `head`, the names of the languages in `state` separated by commas
// (or `none` if there are none), and a newline.
static Status append_language_names(const Languages *languages, LanguageState state,
                                    const char *head, const char *none, StrBuf *out,
                                    isize *out_count) {
    isize i, n = 0;
    *out_count = 0;
    TRY(strbuf_append(out, str_from_cstr(head)));
    for (i = 0; i < languages->count; i++) {
        if (languages->items[i].state != state) continue;
        TRY(strbuf_appendf(out, "%s%s", n > 0 ? ", " : "", languages->items[i].name));
        n++;
    }
    TRY(strbuf_appendf(out, "%s\n", n > 0 ? "" : none));
    *out_count = n;
    return CX_OK;
}

// Background job for --health: probes optional tools, compilers and every
// configured language server on PATH while the grammar queries compile on
// the other worker threads. Uses its own arenas; nothing is shared.
typedef struct HealthProbeJob {
    Arena perm;
    Arena scratch;
    Health health;
    Str c_compiler;
    Str cxx_compiler;
    bool has_c_compiler;
    bool has_cxx_compiler;
    Str *server_names;
    Str *server_paths;
    isize server_count;
    Status status;
} HealthProbeJob;

static void health_probe_work(Job *job, void *user) {
    HealthProbeJob *p = user;
    (void)job;
    p->status = health_probe(&p->health, &p->perm, &p->scratch);
    if (p->status != CX_OK) return;
    p->has_c_compiler = grammar_install_find_compiler(&p->perm, &p->c_compiler);
    p->has_cxx_compiler = grammar_install_find_cxx_compiler(&p->perm, &p->cxx_compiler);
    if (p->server_count > 0) {
        p->status = os_find_commands(&p->perm, &p->scratch, p->server_names, p->server_count,
                                     p->server_paths);
    }
}

static void health_probe_done(void *user, bool cancelled) {
    (void)user;
    (void)cancelled;
    prof_mark("health probed");
}

// Keeps up to HEALTH_LOAD_CONCURRENCY grammar loads in flight at once,
// starting the largest grammar libraries first so the worker pool finishes
// near the time of the single slowest grammar instead of trailing on one.
enum { HEALTH_LOAD_CONCURRENCY = 8 };

typedef struct HealthLoads {
    Languages *languages;
    LanguageBackground background;
    Arena *scratch;
    isize *order;
    isize count;
    isize next;
    Status status;
} HealthLoads;

static void health_loads_pump(HealthLoads *hl) {
    while (hl->status == CX_OK && hl->next < hl->count &&
           hl->languages->loads_running < HEALTH_LOAD_CONCURRENCY) {
        Language *lang = &hl->languages->items[hl->order[hl->next++]];
        Err ignored = {0};
        Status st = language_load_soon(hl->languages, lang, &hl->background, hl->scratch, &ignored);
        if (st != CX_OK) hl->status = st;
    }
}

static void health_loads_wake(void *user) {
    health_loads_pump(user);
}

// Size in bytes of `language`'s installed grammar library, or 0 if none is
// present in any runtime directory: used only to order the parallel loads.
static i64 grammar_library_size(const Languages *languages, const Language *language,
                                Arena *scratch) {
    ArenaMark mark = arena_mark(scratch);
    Str file = {0};
    i64 size = 0;
    isize d;
    if (str_concat(scratch, str_from_cstr(language->name), S(CX_DYLIB_SUFFIX), &file) == CX_OK) {
        for (d = 0; d < languages->runtime_dir_count; d++) {
            Str dir, path;
            FileStat info;
            if (path_join(scratch, languages->runtime_dirs[d], S("grammars"), &dir) != CX_OK ||
                path_join(scratch, dir, file, &path) != CX_OK) {
                continue;
            }
            if (file_stat(scratch, path, &info) == CX_OK && !info.is_dir) {
                size = info.size;
                break;
            }
        }
    }
    arena_rewind(mark);
    return size;
}

// The syntax half of --health: where grammars are looked for, and which
// of the languages celix knows have one that loads. `install` names the page
// that says how to get what is missing.
static Status append_syntax_report(const App *app, bool has_runtime, const Err *problems,
                                   const HealthProbeJob *probe, Str install, StrBuf *out) {
    const Languages *languages = &app->editor.languages;
    isize i, ready = 0;

    TRY(strbuf_append(out, S("syntax\n")));
    if (!has_runtime) {
        return strbuf_append(
            out, S("  no runtime directory could be found; no syntax highlighting\n"));
    }
    // In the order they are searched.
    for (i = 0; i < languages->runtime_dir_count; i++) {
        Str dir = languages->runtime_dirs[i];
        TRY(strbuf_appendf(out, "  %s %.*s\n", i == 0 ? "runtime " : "        ", (int)dir.len,
                           (const char *)dir.ptr));
    }
    if (!problems) {
        return strbuf_append(out, S("  out of memory; the grammars were not checked\n"));
    }
    TRY(append_language_names(languages, LANGUAGE_READY, "  grammars ", "none installed", out,
                              &ready));
    for (i = 0; i < languages->count; i++) {
        if (languages->items[i].state != LANGUAGE_BROKEN) continue;
        TRY(strbuf_appendf(out, "  broken   %s: %s\n", languages->items[i].name, problems[i].msg));
    }
    for (i = 0; i < languages->count; i++) {
        if (languages->items[i].problems) {
            TRY(strbuf_appendf(out, "  queries  %s: %s\n", languages->items[i].name,
                               languages->items[i].problems));
        }
    }
    // The languages known that have no grammar yet, and how to get one.
    if (ready < languages->count) {
        isize missing = 0;
        TRY(append_language_names(languages, LANGUAGE_MISSING, "  missing  ", "none", out,
                                  &missing));
        if (missing > 0) {
            TRY(strbuf_append(out, S("           (celix --grammar install <language> gets one)\n")));
        }
    }
    if (app->editor.languages_report.problems > 0) {
        TRY(strbuf_appendf(out, "  languages.toml: %s%s\n", app->editor.languages_report.first,
                           app->editor.languages_report.problems > 1 ? " (and more)" : ""));
    }
    // What building a grammar would be done with.
    if (probe->has_c_compiler) {
        TRY(strbuf_appendf(out, "  compiler %.*s\n", (int)probe->c_compiler.len,
                           (const char *)probe->c_compiler.ptr));
    } else {
        TRY(strbuf_appendf(
            out,
            "  compiler MISSING  grammars cannot be built until a C compiler is installed\n"
            "           (%.*s says how; git is needed too, see above)\n",
            (int)install.len, (const char *)install.ptr));
    }
    if (probe->has_cxx_compiler) {
        TRY(strbuf_appendf(out, "  c++      %.*s\n", (int)probe->cxx_compiler.len,
                           (const char *)probe->cxx_compiler.ptr));
    } else {
        TRY(strbuf_appendf(out,
                           "  c++      none  only a few grammars have a part in C++ (%.*s)\n",
                           (int)install.len, (const char *)install.ptr));
    }
    return CX_OK;
}

// The language servers of --health: for each language that names one in
// languages.toml, whether that program is there to be started. `install`
// names the page that says how to get one.
static Status append_server_report(App *app, const HealthProbeJob *probe, Str install,
                                   StrBuf *out) {
    const Languages *languages = &app->editor.languages;
    isize i, found = 0, named = 0;

    TRY(strbuf_append(out, S("language servers\n")));
    for (i = 0; i < languages->count; i++) {
        const Language *language = &languages->items[i];
        isize k;
        for (k = 0; k < language->server_count; k++) {
            const LanguageCommand *server = &language->servers[k];
            ArenaMark mark = arena_mark(&app->scratch);
            Str path = probe->server_paths[named];
            Str command = {0};
            Status st;
            named++;
            st = str_join(&app->scratch, server->args, server->count, S(" "), &command);
            if (st != CX_OK) {
                TRY(strbuf_appendf(out, "  %-12s command line: out of memory\n", language->name));
            }
            if (path.len > 0) {
                TRY(strbuf_appendf(out, "  %-12s %-36.*s %.*s\n", language->name,
                                   (int)command.len, (const char *)command.ptr, (int)path.len,
                                   (const char *)path.ptr));
                found++;
            } else {
                TRY(strbuf_appendf(out, "  %-12s %-36.*s not installed\n", language->name,
                                   (int)command.len, (const char *)command.ptr));
            }
            arena_rewind(mark);
        }
    }
    if (named == 0) {
        TRY(strbuf_append(out, S("  none is named in languages.toml\n")));
    } else if (found < named) {
        TRY(strbuf_appendf(out,
                           "  (a server is used once it is installed and on PATH: %.*s)\n",
                           (int)install.len, (const char *)install.ptr));
    }
    return CX_OK;
}

// The plugins of --health: the entry files are read as a session reads
// them, and every plugin is loaded, those with a trigger too, so that one
// that fails is named here.
static Status append_plugin_report(App *app, StrBuf *out) {
    Err problem = {0};
    if (plugins_start(&app->plugins, &app->editor, &app->perm, NULL, &problem) != CX_OK) {
        return strbuf_appendf(out, "plugins\n  off: %s\n", problem.msg);
    }
    plugins_load_all(&app->plugins);
    if (plugins_report(&app->plugins, out) != CX_OK) {
        return strbuf_append(out, S("plugins\n  out of memory; no report\n"));
    }
    return CX_OK;
}

// The memory of --health: the most each of the main arenas held at once in
// this run, which loaded the configuration and every grammar, against what
// it reserves; for tuning the reservations.
static Status append_memory_report(const App *app, StrBuf *out) {
    const Editor *ed = &app->editor;
    const struct {
        const char *name;
        const Arena *arena;
    } arenas[] = {
        {"session", &app->perm},       {"scratch", &app->scratch},
        {"text", &ed->rope_arena},     {"config", &ed->config_arena},
        {"prompt", &ed->prompt_arena}, {"languages", &ed->languages.arena},
        {"plugins", &app->plugins.interp.arena},
    };
    usize i;
    TRY(strbuf_append(out, S("memory (the most each arena held in this check)\n")));
    for (i = 0; i < ARRAY_COUNT(arenas); i++) {
        if (arenas[i].arena->reserved == 0) continue;
        TRY(strbuf_appendf(out, "  %-10s %10.1f KiB of %6llu MiB reserved\n", arenas[i].name,
                           (double)arenas[i].arena->peak / 1024.0,
                           (unsigned long long)(arenas[i].arena->reserved >> 20)));
    }
    return CX_OK;
}

static Status run_health(App *app, Err *err) {
    HealthProbeJob probe = {0};
    HealthLoads loads = {0};
    Languages *languages = &app->editor.languages;
    Err *problems = NULL;
    Str install;
    StrBuf report;
    bool editor_up = false, has_runtime = false;
    isize i, k, n;
    Status st;

    st = editor_init(&app->editor, &app->perm, &app->scratch, err);
    if (st != CX_OK) return st;
    editor_up = true;
    // The configuration is checked by loading it exactly as the editor
    // would, into an editor that never starts.
    st = editor_load_config(&app->editor, app->opt.config, err);
    if (st != CX_OK) goto done;
    st = config_report_legacy_keys(&app->editor);
    if (st != CX_OK) {
        st = ERR(err, st, "cannot check the key bindings");
        goto done;
    }
    has_runtime = editor_find_runtime(&app->editor) == CX_OK && languages->runtime_dir_count > 0;

    // Prepare the PATH probe job in its own arenas so it can run alongside
    // the grammar loads on the worker pool.
    st = arena_init(&probe.perm, MB(4));
    if (st == CX_OK) st = arena_init(&probe.scratch, MB(4));
    if (st != CX_OK) {
        st = ERR(err, st, "out of memory");
        goto done;
    }
    for (i = 0; i < languages->count; i++) probe.server_count += languages->items[i].server_count;
    if (probe.server_count > 0) {
        probe.server_names = ARENA_ARRAY(&probe.perm, Str, probe.server_count);
        probe.server_paths = ARENA_ARRAY(&probe.perm, Str, probe.server_count);
        if (!probe.server_names || !probe.server_paths) {
            st = ERR(err, CX_ERR_OOM, "out of memory");
            goto done;
        }
        n = 0;
        for (i = 0; i < languages->count; i++) {
            for (k = 0; k < languages->items[i].server_count; k++) {
                st = str_copy(&probe.perm, languages->items[i].servers[k].args[0],
                              &probe.server_names[n++]);
                if (st != CX_OK) {
                    st = ERR(err, st, "out of memory");
                    goto done;
                }
            }
        }
    }

    st = loop_create(&app->perm, &app->loop, err);
    if (st != CX_OK) goto done;

    // Start the PATH probe and the parallel grammar loads on the worker pool.
    st = job_start(app->loop, health_probe_work, health_probe_done, &probe, NULL, err);
    if (st != CX_OK) goto done;

    if (has_runtime && languages->count > 0) {
        problems = ARENA_ARRAY(&app->perm, Err, languages->count + 1);
        if (problems) {
            isize *order = ARENA_ARRAY(&app->scratch, isize, languages->count);
            i64 *sizes = ARENA_ARRAY(&app->scratch, i64, languages->count);
            if (!order || !sizes) {
                problems = NULL;
            } else {
                for (i = 0; i < languages->count; i++) {
                    problems[i] = (Err){0};
                    order[i] = i;
                    sizes[i] = grammar_library_size(languages, &languages->items[i], &app->scratch);
                }
                for (i = 1; i < languages->count; i++) {
                    isize idx = order[i];
                    i64 sz = sizes[idx];
                    isize j = i;
                    while (j > 0 && sizes[order[j - 1]] < sz) {
                        order[j] = order[j - 1];
                        j--;
                    }
                    order[j] = idx;
                }
                loads = (HealthLoads){
                    .languages = languages,
                    .background = {.loop = app->loop, .wake = health_loads_wake, .user = &loads},
                    .scratch = &app->scratch,
                    .order = order,
                    .count = languages->count,
                };
                health_loads_pump(&loads);
            }
        }
    }

    st = loop_run(app->loop);
    if (st == CX_OK && problems) {
        for (i = 0; i < languages->count; i++) {
            if (languages->items[i].state == LANGUAGE_BROKEN) {
                Status loaded = language_load_soon(languages, &languages->items[i],
                                                   &loads.background, &app->scratch, &problems[i]);
                (void)loaded; // shown below from `state` and `problems`
            } else if (languages->items[i].state == LANGUAGE_UNLOADED) {
                Status loaded =
                    language_load(languages, &languages->items[i], &app->scratch, &problems[i]);
                (void)loaded;
            }
        }
    }
    loop_destroy(app->loop);
    app->loop = NULL;
    if (st != CX_OK) {
        st = ERR(err, st, "health check failed");
        goto done;
    }
    if (probe.status != CX_OK) {
        st = ERR(err, probe.status, "health probe failed");
        goto done;
    }

    // Where it is not to be found, only the page's place goes unsaid.
    if (editor_doc_path(&app->perm, S("INSTALL.md"), &install) != CX_OK) {
        install = S("INSTALL.md in celix's documentation");
    }

    // Format the whole report into one buffer and write it in a single call
    // so terminal output arrives cleanly instead of trickling line by line.
    strbuf_init(&report, &app->perm);
    st = health_append(&probe.health, &report);
    if (st == CX_OK) {
        st = append_config_report(&app->editor.config, app->editor.theme_name, &report);
    }
    if (st == CX_OK) {
        st = append_syntax_report(app, has_runtime, problems, &probe, install, &report);
    }
    if (st == CX_OK) st = append_server_report(app, &probe, install, &report);
    if (st == CX_OK) st = append_plugin_report(app, &report);
    if (st == CX_OK) st = append_memory_report(app, &report);
    if (st != CX_OK) {
        st = ERR(err, st, "cannot build the health report");
        goto done;
    }
    if (fwrite(report.ptr, 1, (usize)report.len, stdout) != (usize)report.len ||
        fflush(stdout) != 0) {
        st = ERR(err, CX_ERR_IO, "cannot write to standard output");
    }

done:
    if (app->loop) {
        loop_destroy(app->loop);
        app->loop = NULL;
    }
    if (probe.scratch.base) arena_destroy(&probe.scratch);
    if (probe.perm.base) arena_destroy(&probe.perm);
    plugins_destroy(&app->plugins);
    // Unlike a session, this one is torn down: it is not in a hurry,
    // and the grammars it loaded are not memory the system reclaims
    // unseen by a leak checker.
    if (editor_up) editor_destroy(&app->editor);
    return st;
}

// ---------------------------------------------------------------------------
// Frames
// ---------------------------------------------------------------------------

static Status fit_to_terminal(App *app);

// True if any visible window still has no text to show, or is still seeking
// its start-up cursor line, in an initial background file load: start-up
// waits for that before replacing the terminal screen.
static bool windows_loading(const Editor *ed) {
    LayoutRect rects[LAYOUT_NODES_MAX];
    isize i;
    editor_place_windows(ed, rects);
    for (i = 0; i < LAYOUT_NODES_MAX; i++) {
        const Window *w = ed->windows[i];
        const Document *d = w && w->buffer ? &w->buffer->doc : NULL;
        if (!d || rects[i].width == 0 || !d->load) continue;
        if (d->text.len == 0 || file_load_seeking(d->load)) return true;
    }
    return false;
}

// True if the session is already on screen and a visible window just started
// a background file load with zero bytes read so far, with no prompt,
// message, dialog or notification waiting to be shown: skips painting an
// empty frame before the first chunk arrives.
static bool windows_awaiting_first_chunk(const Editor *ed) {
    LayoutRect rects[LAYOUT_NODES_MAX];
    isize i;
    if (ed->mode != MODE_NORMAL || ed->message[0] != 0 || ed->dialog.box.shown ||
        ed->notification_count > 0) {
        return false;
    }
    editor_place_windows(ed, rects);
    for (i = 0; i < LAYOUT_NODES_MAX; i++) {
        const Window *w = ed->windows[i];
        if (!w || rects[i].width == 0) continue;
        if (w->buffer && w->buffer->doc.load && w->buffer->doc.text.len == 0) return true;
    }
    return false;
}

static Status draw(App *app) {
    TtySize size;
    ViewCursor cursor = {0, 0, false};
    bool was_entered = app->screen.entered;
    Status st = CX_OK;
    PROF_ZONE("draw");
    // The loop is made after the first frames: from then on what the log
    // keeps goes to its file, before the frame that may say it could not.
    if (app->loop) editor_log_flush(&app->editor);
    // What the editor asked of the terminal itself (a yank, by OSC 52)
    // goes out before the frame once the screen is up, or right after
    // entering when this frame is the first.
    if (was_entered && app->editor.terminal_out.len > 0) {
        st = tty_write(strbuf_str(&app->editor.terminal_out));
        strbuf_clear(&app->editor.terminal_out);
    }
    // The terminal says when its size changes, but that word can go
    // missing (it is a signal, or on Windows a console event that not
    // every host passes on). Asking costs a few microseconds: so ask, and
    // a frame is never drawn for a size the window no longer has.
    if (st == CX_OK && tty_size(&size) == CX_OK &&
        (size.columns != app->screen.width || size.rows != app->screen.height)) {
        st = fit_to_terminal(app);
    }
    screen_set_color_level(&app->screen,
                           app->editor.true_color ? COLOR_LEVEL_TRUE : app->detected_colors);
    if (st == CX_OK && app->screen.modes.mouse != app->editor.mouse) {
        st = screen_set_mouse(&app->screen, app->editor.mouse);
        if (st == CX_OK && app->tty.saved) st = tty_set_mouse(&app->tty, app->editor.mouse, NULL);
    }
    if (st == CX_OK) st = editor_render(&app->editor, screen_grid(&app->screen), &cursor);
    // The editor asks for the terminal's own cursor only where its mode's
    // shape is not a block, in insert mode and on the command line.
    // Elsewhere the cursor is a styled cell in the frame.
    if (st == CX_OK) {
        // What the frame cannot reach is to be the theme's colour too.
        screen_set_background(&app->screen, app->editor.theme.text.bg);
        st = screen_present(&app->screen, cursor.x, cursor.y, editor_cursor_shape(&app->editor),
                            cursor.visible);
    }
    if (st == CX_OK && !was_entered && app->editor.terminal_out.len > 0) {
        st = tty_write(strbuf_str(&app->editor.terminal_out));
        strbuf_clear(&app->editor.terminal_out);
    }
    if (st == CX_OK && !was_entered && !app->first_frame_marked) {
        app->first_frame_marked = true;
        prof_mark("first frame");
    }
    if (st == CX_OK && app->screen.entered && app->input && !app->screen_queried) {
        app->screen_queried = true;
        st = screen_query(&app->screen);
    }
    PROF_ZONE_END();
    PROF_FRAME();
    return st;
}

// Records a failure from inside a callback and ends the session.
static void fail(App *app, Status st) {
    if (st == CX_OK) return;
    if (app->failure == CX_OK) app->failure = st;
    if (app->loop) loop_stop(app->loop);
}

static Status fit_to_terminal(App *app) {
    TtySize size;
    // With no terminal (a dry run) the default size stands.
    if (tty_size(&size) != CX_OK) size = (TtySize){80, 24};
    editor_resize(&app->editor, size.columns, size.rows);
    return screen_resize(&app->screen, app->editor.width, app->editor.height);
}

// ---------------------------------------------------------------------------
// Input
// ---------------------------------------------------------------------------

// Acts on one event. Returns whether it went to the editor, and so may have
// changed what is to be shown. The terminal's answers to the queries go to
// the screen: they change how frames are sent, not what is in them. Two
// reach the editor as well: a light or dark background chooses the theme
// (editor_set_terminal_light), and the device attributes, which come last,
// show that the terminal has no kitty keyboard protocol if no report of its
// flags came before them: the user's bindings of keys it cannot tell apart
// are then reported (config_report_legacy_keys). A reply after which the
// editor has said something (a message) counts as a change too, and so does
// one that makes the frame on the terminal wrong (screen_take_reply).
static bool handle_event(App *app, const InputEvent *e) {
    switch (e->kind) {
    case INPUT_KEY:
        if (!app->screen.entered && key_eq(e->key, key_new('c', KEY_MOD_CTRL))) {
            app->editor.exit_code = 130;
            app->editor.quit = true;
            return true;
        }
        editor_handle_key(&app->editor, e->key);
        return true;
    case INPUT_PASTE: editor_paste_piece(&app->editor, e->text, e->paste_end); return true;
    case INPUT_MOUSE: return editor_handle_mouse(&app->editor, e);
    case INPUT_REPLY: {
        const TermCaps *caps = &app->screen.caps;
        isize said = app->editor.messages_said;
        bool changed = false, stale = false;
        fail(app, screen_take_reply(&app->screen, e, &stale));
        if (e->reply_final == ']' && color_is_rgb(caps->reported_background)) {
            changed = editor_set_terminal_light(&app->editor,
                                                color_is_light(caps->reported_background));
        }
        if (e->reply_final == 'c' && !caps->kitty_keyboard && !app->editor.legacy_keys) {
            fail(app, config_report_legacy_keys(&app->editor));
        }
        return changed || stale || app->editor.messages_said != said;
    }
    case INPUT_FOCUS_IN:
        editor_focus_gained(&app->editor);
        return true;
    case INPUT_FOCUS_OUT:
        return editor_focus_lost(&app->editor) || app->editor.events.on;
    case INPUT_UNKNOWN: return false; // not acted on yet
    }
    return false;
}

// Hands the terminal back and stops, as a shell's Ctrl-Z would; when the
// shell continues the editor, takes the terminal again and redraws all of
// it, at whatever size the window has by then. Where there is no job
// control, says so and carries on.
static Status suspend_session(App *app) {
    Err err = {0};
    Status stopped;

    if (!tty_can_suspend()) {
        editor_message(&app->editor, true, "Suspending is not possible on this system");
        return CX_OK;
    }
    screen_leave(&app->screen);
    tty_raw_leave(&app->tty);
    stopped = tty_suspend();
    TRY(tty_raw_enter(&app->tty, &err));
    if (stopped != CX_OK) {
        editor_message(&app->editor, true, "Cannot suspend: %s", status_name(stopped));
    }
    return fit_to_terminal(app);
}

// Draws a frame if anything may have changed; ends the session if the user
// has quit.
static void after_input(App *app, bool changed) {
    bool ready;
    if (app->editor.quit) {
        if (app->plugins.interp.lua) plugins_before_quit(&app->plugins);
        loop_stop(app->loop);
        return;
    }
    if (app->editor.suspend) {
        app->editor.suspend = false;
        fail(app, suspend_session(app));
        if (app->failure != CX_OK) return;
        changed = true;
    }
    if (app->editor.redraw) {
        app->editor.redraw = false;
        fail(app, fit_to_terminal(app));
        if (app->failure != CX_OK) return;
        changed = true;
    }
    ready = app->screen.entered ? !windows_awaiting_first_chunk(&app->editor)
                                : !windows_loading(&app->editor);
    if (ready && (changed || !app->screen.entered)) {
        fail(app, draw(app));
        // After the frame, which is what finds a document's language: a plugin
        // that loads for it gets a frame of its own.
        if (plugins_tick(&app->plugins)) fail(app, draw(app));
    } else if (app->screen.entered && plugins_tick(&app->plugins)) {
        fail(app, draw(app));
    }
    if (!app->editor.quit && app->failure == CX_OK && app->input) {
        tty_input_drain_kept(app->input);
    }
}

static void on_wake_timer(void *user) {
    App *app = user;
    loop_timer_cancel(app->wake_timer);
    app->wake_timer = NULL;
    after_input(app, true);
}

// The editor changed something by itself (search results came in). The
// frame is drawn when the callback that asked for it has returned, so that
// it shows what that callback went on to change (a module may ask first and
// then open a prompt or make an edit), and what is asked for several times
// in one turn of the loop is drawn once.
static void on_editor_wake(void *user) {
    App *app = user;
    Err err = {0};
    if (app->wake_timer || app->editor.quit) return;
    fail(app, loop_timer_start(app->loop, 0, 0, on_wake_timer, app, &app->wake_timer, &err));
}

static void on_escape_timer(void *user);

// A lone ESC is only known to be the Escape key once nothing has followed
// it for a moment. One timer, started when something is left pending.
static void arm_escape_timer(App *app) {
    Err err = {0};
    if (app->escape_timer || !input_parser_has_pending(&app->parser)) return;
    fail(app, loop_timer_start(app->loop, (u64)app->editor.escape_delay_ms, 0, on_escape_timer,
                               app, &app->escape_timer, &err));
}

static void on_escape_timer(void *user) {
    App *app = user;
    InputEvent e;
    bool changed = false;
    loop_timer_cancel(app->escape_timer);
    app->escape_timer = NULL;
    // More input may have arrived since the timer was set; wait out the
    // remainder rather than cut a sequence in two.
    if (loop_now_ms(app->loop) - app->last_input_ms < (u64)app->editor.escape_delay_ms) {
        arm_escape_timer(app);
        return;
    }
    app->editor.now_ms = (i64)loop_now_ms(app->loop);
    while (input_parser_flush(&app->parser, &e)) {
        if (handle_event(app, &e)) changed = true;
    }
    after_input(app, changed);
}

// A reply to a query arrives in one piece or in several; the parser holds
// the start of one until the rest comes, as it does for a key. A reply cut
// after its ESC, with the rest later than the Escape delay, is read as the
// Escape key and typing, as a key's sequence would be. Replies are marked
// with '?', so a whole one is never taken for a key.
static void on_input(void *user, Str bytes) {
    App *app = user;
    InputEvent e;
    bool changed = false;
    PROF_ZONE("input");
    app->last_input_ms = loop_now_ms(app->loop);
    app->editor.now_ms = (i64)app->last_input_ms;
    while (input_parser_next(&app->parser, &bytes, &e)) {
        if (handle_event(app, &e)) changed = true;
    }
    arm_escape_timer(app);
    // A paste changes nothing on screen until its last piece is in.
    after_input(app, changed && !app->parser.in_paste);
    PROF_ZONE_END();
}

static void on_disk_timer(void *user) {
    App *app = user;
    app->editor.now_ms = (i64)loop_now_ms(app->loop);
    if (disk_watch_poll(&app->editor)) after_input(app, true);
}

static void on_undo_timer(void *user) {
    App *app = user;
    app->editor.now_ms = (i64)loop_now_ms(app->loop);
    if (undo_log_flush_all(&app->editor)) after_input(app, true);
}

// What start-up put off, so that the first frames did not wait for it: the
// probe of external tools, which global search would otherwise make on its
// first use. Nothing is lost if it fails; the search probes again.
static void on_deferred_work(void *user) {
    App *app = user;
    Status st;
    loop_timer_cancel(app->deferred_timer);
    app->deferred_timer = NULL;
    st = editor_probe_health_soon(&app->editor);
    if (st != CX_OK) log_write(&app->editor.log, LOG_WARN, "tools not probed: %s", status_name(st));
}

static void on_resize(void *user) {
    App *app = user;
    Status st = fit_to_terminal(app);
    if (st == CX_OK && (app->screen.entered || !windows_loading(&app->editor))) {
        st = draw(app);
    }
    fail(app, st);
}

// Something outside asked the editor to end (platform/shutdown.h): there is
// no one to ask about unsaved changes, so they go to recovery files, and the
// session ends as :quit! would, with the exit status a shell gives a program
// the signal ended.
static void on_shutdown(void *user, i32 signal, const char *name) {
    App *app = user;
    isize written = 0;
    // A failure is in the log already, and nothing more can be done for it.
    Status st = recovery_write_all(&app->editor, app->recovery_dir, &written);
    (void)st;
    log_write(&app->editor.log, LOG_WARN, "ended by %s; %lld recovery files written", name,
              (long long)written);
    app->editor.exit_code = 128 + signal;
    app->editor.quit = true;
    app->ended_from_outside = true;
    loop_stop(app->loop);
}

// The terminal's input ended without a signal saying so (the other end of a
// pseudo-terminal closed, standard input was shut): the session ends as a
// hangup would end it.
static void on_input_end(void *user) {
    on_shutdown(user, 1, "the end of terminal input");
}

static bool on_poll_interrupt(void *user) {
    App *app = user;
    return tty_input_poll_interrupt(app->input);
}

// ---------------------------------------------------------------------------
// The session
// ---------------------------------------------------------------------------

static TermCaps detect_caps(App *app) {
    Str colorterm, term, wt;
    // Each of these is simply absent on many systems.
    if (os_env_get(&app->perm, S("COLORTERM"), &colorterm) != CX_OK) colorterm = (Str){0};
    if (os_env_get(&app->perm, S("TERM"), &term) != CX_OK) term = (Str){0};
    if (os_env_get(&app->perm, S("WT_SESSION"), &wt) != CX_OK) wt = (Str){0};
    return term_caps_from_environment(colorterm, term, wt.len > 0);
}

// Opens `path` (at `line`:`column` when `line > 0`), in a new split if `split`
// is true. Records any failure on `app` rather than stopping the session; sets
// `*shown` on success. Fails only on an internal error (such as out of memory
// splitting a window).
static Status open_one_file(App *app, Str path, i32 line, i32 column, bool split, bool *shown,
                            const char *missing_message) {
    Err failure = {0};
    Window *made = NULL;
    Status st;

    if (split) {
        Window *before = app->editor.window;
        TRY(editor_split(&app->editor, app->opt.split == ARGS_SPLIT_VERTICAL));
        if (app->editor.window != before) made = app->editor.window;
    }
    if (path.len == 0 && missing_message) {
        st = ERR(&failure, CX_ERR_NOT_FOUND, "%s", missing_message);
    } else {
        st = line > 0 ? editor_open_at(&app->editor, path, line, column, &failure)
                      : editor_open(&app->editor, path, &failure);
    }
    if (st == CX_OK) {
        *shown = true;
        return CX_OK;
    }
    if (made) TRY(editor_close_window(&app->editor, made));
    if (failure.msg[0] == 0) {
        // Only the message is wanted: the failure itself is counted below.
        Status said = ERR(&failure, st, "cannot open '%.*s': %s", (int)path.len,
                          (const char *)path.ptr, status_name(st));
        (void)said;
    }
    if (app->open_failures++ == 0) app->first_open_failure = failure;
    return CX_OK;
}

// Opens the files named on the command line, from `next_file` on (and the
// configuration file first when `--edit-config` was given). One that does not
// open does not stop the others; the message line says why the first did not,
// and how many more did not. With a split asked for, each file after the first
// opens in a new window, or where the last one opened when there is no room
// for another; a window whose file does not open closes again. Without one,
// only the first buffer is shown: before the first frame (`first_frame`) the
// files stop opening once it is there, and the rest are opened after the
// frame. Each is shown as it opens; the first is the one to start on.
static Status open_files(App *app, bool have_piped_text, bool first_frame) {
    Window *first = app->editor.window;
    bool shown = have_piped_text, opened_any = false;
    int failures_before = app->open_failures;

    if (first_frame && app->opt.edit_config) {
        opened_any = true;
        TRY(open_one_file(app, app->editor.config.path, app->opt.line, 0,
                          app->opt.split != ARGS_SPLIT_NONE && shown, &shown,
                          "The system gives no place for a configuration file"));
    }

    for (; app->next_file < app->opt.file_count; app->next_file++) {
        int i = app->next_file;
        Str name = str_from_cstr(app->opt.files[i]);
        Str file = name;
        i32 line = i == 0 && !app->opt.edit_config ? app->opt.line : 0, column = 0;
        if (first_frame && shown && app->opt.split == ARGS_SPLIT_NONE) break;
        opened_any = true;
        {
            Str stripped;
            i32 at_line, at_column;
            FileStat found;
            if (args_split_position(name, &stripped, &at_line, &at_column) &&
                file_stat(&app->scratch, name, &found) != CX_OK) {
                file = stripped;
                line = at_line;
                column = at_column;
            }
        }
        TRY(open_one_file(app, file, line, column, app->opt.split != ARGS_SPLIT_NONE && shown,
                          &shown, NULL));
    }
    if (app->open_failures == 1 && failures_before == 0) {
        editor_message(&app->editor, true, "%s", app->first_open_failure.msg);
    } else if (app->open_failures > failures_before) {
        editor_message(&app->editor, true, "%s (and %d more could not be opened)",
                       app->first_open_failure.msg, app->open_failures - 1);
    }
    if (!opened_any) return CX_OK;
    if (app->editor.layout.window_count > 1) {
        TRY(editor_focus_window(&app->editor, first));
    } else if (app->editor.buffer_count > 1) {
        TRY(editor_show_buffer(&app->editor, app->editor.buffers[0]));
    }
    return CX_OK;
}

static MUST_CHECK Status prime_visible_loads(App *app, Err *err) {
    LayoutRect rects[LAYOUT_NODES_MAX];
    isize i;
    editor_place_windows(&app->editor, rects);
    for (i = 0; i < LAYOUT_NODES_MAX; i++) {
        Window *w = app->editor.windows[i];
        if (rects[i].width > 0 && w && w->buffer && w->buffer->doc.load) {
            TRY(file_load_prime(&app->editor, &w->buffer->doc, err));
        }
    }
    return CX_OK;
}

// Everything up to the first frame. Nothing here may use the event loop:
// it is still being set up on another thread (see README, Performance).
static Status start_editor(App *app, Err *err) {
    const TermModes modes = {false, true, true}; // mouse is decided by the configuration
    Arena piped = {0};
    Str piped_text = {0};
    bool have_piped_text = false;
    bool have_terminal;
    Status st;

    if (tty_input_is_piped()) {
        File in;
        have_piped_text = app->opt.read_stdin || (app->opt.file_count == 0 && !app->opt.edit_config);
        if (have_piped_text) {
            file_stdin(&in);
            st = arena_init(&piped, GB(1));
            if (st == CX_OK) st = file_read_to_end(&piped, &in, STDIN_TEXT_MAX, &piped_text);
            if (st != CX_OK) {
                arena_destroy(&piped);
                return ERR(err, st, "cannot read the text given on standard input: %s",
                           st == CX_ERR_OVERFLOW ? "it is too long" : status_name(st));
            }
        }
        st = tty_reopen_input(err);
        if (st != CX_OK) {
            arena_destroy(&piped);
            return st;
        }
    }
    have_terminal = tty_is_terminal();
    if (!have_terminal && !app->opt.exit_when_ready) {
        arena_destroy(&piped);
        return ERR(err, CX_ERR_UNSUPPORTED, "celix needs a terminal to run in");
    }
    if (have_terminal) TRY(tty_raw_enter(&app->tty, err));
    prof_mark("terminal in raw mode");

    st = screen_init(&app->screen, detect_caps(app), modes, !have_terminal);
    app->detected_colors = app->screen.caps.colors;
    if (st != CX_OK) return ERR(err, st, "cannot set up the screen");
    app->screen_ready = true;
    TRY(editor_init(&app->editor, &app->perm, &app->scratch, err));
    app->editor_ready = true;
    app->editor.log.level = app->opt.verbose >= 2   ? LOG_DEBUG
                            : app->opt.verbose == 1 ? LOG_INFO
                                                    : LOG_WARN;
    // Made full now, so that a :cd later does not move it. Where the working
    // directory cannot be read, it stays as given, which comes to the same.
    if (app->opt.log.len > 0 &&
        os_full_path(&app->perm, app->opt.log, &app->editor.log_path) != CX_OK) {
        app->editor.log_path = app->opt.log;
    }
    log_write(&app->editor.log, LOG_INFO, "celix %s started", CELIX_VERSION);
    app->editor.use_system_clipboard = true;
    app->editor.terminal_clipboard = have_terminal;
    app->editor.use_language_servers = true;
    app->editor.use_version_control = true;
    if (recent_files_keep(&app->editor) != CX_OK) {
        log_write(&app->editor.log, LOG_WARN, "the recent files are not kept: no data directory");
    }
    prof_mark("editor ready");
    TRY(editor_load_config(&app->editor, app->opt.config, err));
    prof_mark("configuration loaded");
    // After the configuration, whose `undo-file` says whether the buffer
    // there is already is to have a log.
    if (undo_log_keep(&app->editor) != CX_OK) {
        log_write(&app->editor.log, LOG_WARN, "undo history is not kept: no state directory");
    }
    if (editor_grammar_prompt_keep(&app->editor) != CX_OK) {
        log_write(&app->editor.log, LOG_WARN,
                  "grammar prompt preference is not kept: no state directory");
    }
    // What entering turns on; a later change of the setting is applied by
    // each frame.
    app->screen.modes.mouse = app->editor.mouse;
    if (have_terminal) TRY(tty_set_mouse(&app->tty, app->editor.mouse, err));

    // The list of languages, when there is text to show: read before the
    // first frame so that a document's tab width and syntax highlighting are
    // rendered on the very first frame without flicker. Otherwise after the
    // first frame.
    if (app->opt.file_count > 0 || app->opt.edit_config || have_piped_text) {
        st = editor_find_runtime(&app->editor);
        if (st != CX_OK) {
            arena_destroy(&piped);
            return ERR(err, st, "cannot read the list of languages: %s", status_name(st));
        }
        prof_mark("languages read");
    }

    if (have_piped_text) TRY(editor_open_text(&app->editor, piped_text, err));
    arena_destroy(&piped);
    // Before the files open: the windows of --vsplit and --hsplit must fit
    // the terminal's size, not the default.
    st = fit_to_terminal(app);
    if (st != CX_OK) return ERR(err, st, "cannot set up the screen");
    TRY(open_files(app, have_piped_text, true));
    TRY(prime_visible_loads(app, err));
    prof_mark("file loaded");

    if (!windows_loading(&app->editor) || app->opt.exit_when_ready) {
        st = draw(app);
        if (st != CX_OK) return ERR(err, st, "cannot draw the first frame");
    }
    return CX_OK;
}

// From the first frame until the user quits.
static Status run_editor(App *app, Err *err) {
    Status st = CX_OK;
    // The list of languages if none was needed for the first frame, and the
    // files named on the command line that the first frame did not show.
    {
        isize said = app->editor.messages_said;
        bool more_files = app->next_file < app->opt.file_count;
        if (app->editor.languages.runtime_dir_count == 0) {
            st = editor_find_runtime(&app->editor);
        }
        if (st == CX_OK && more_files) st = open_files(app, false, false);
        if (st == CX_OK && app->screen.entered &&
            (more_files || app->editor.messages_said != said)) {
            st = draw(app);
        }
        if (st != CX_OK) return ERR(err, st, "cannot draw");
    }

    loop_warmup_finish(&app->loop_warmup);
    prof_mark("loop warm-up finished");
    TRY(loop_create(&app->perm, &app->loop, err));
    editor_attach_loop(&app->editor, app->loop, on_editor_wake, app);
    TRY(vcs_refresh_branch(&app->editor));
    input_parser_init(&app->parser);
    TRY(tty_input_start(app->loop, &app->perm, on_input, on_resize, on_input_end, app, &app->input,
                        err));
    prof_mark("reading input");
    TRY(loop_timer_start(app->loop, DISK_POLL_MS, DISK_POLL_MS, on_disk_timer, app,
                         &app->disk_timer, err));
    TRY(loop_timer_start(app->loop, DEFERRED_WORK_MS, 0, on_deferred_work, app,
                         &app->deferred_timer, err));
    TRY(loop_timer_start(app->loop, UNDO_LOG_FLUSH_MS, UNDO_LOG_FLUSH_MS, on_undo_timer, app,
                         &app->undo_timer, err));
    // With the frames up and input being read, ask what the terminal can
    // do. Its answers come in as input, whenever they come.
    if (app->screen.entered && !app->screen_queried) {
        app->screen_queried = true;
        st = screen_query(&app->screen);
        if (st != CX_OK) return ERR(err, st, "cannot ask the terminal what it can do");
    }

    // Ending well. Each is a safeguard the session can do without: one that
    // cannot be set up is logged, and the session goes on.
    {
        Err problem = {0};
        Str log_path = {0};
        if (editor_log_path(&app->editor, &log_path) == CX_OK) {
            app->recovery_dir = path_dir(log_path);
            st = crash_set_log(&app->perm, log_path);
            if (st != CX_OK) {
                log_write(&app->editor.log, LOG_WARN, "a crash will not be logged: %s",
                          status_name(st));
            }
        }
        recovery_arm(&app->recovery, &app->editor, app->recovery_dir);
        if (shutdown_watch_start(app->loop, &app->perm, on_shutdown, app, &app->shutdown,
                                 &problem) != CX_OK) {
            log_write(&app->editor.log, LOG_WARN, "%s", problem.msg);
        }
        if (log_path.len > 0 && watchdog_start(app->loop, &app->perm, log_path, WATCHDOG_STALL_MS,
                                               &app->watchdog, &problem) != CX_OK) {
            log_write(&app->editor.log, LOG_WARN, "%s", problem.msg);
        }
    }

    // Plugins come last of all that start-up does, and only if there is a
    // plugins directory: the keys typed meanwhile wait in the terminal, so
    // they find the plugins' bindings made.
    {
        Err problem = {0};
        isize said = app->editor.messages_said;
        if (plugins_start(&app->plugins, &app->editor, &app->perm, NULL, &problem) != CX_OK) {
            editor_message(&app->editor, true, "Plugins are off: %s", problem.msg);
        }
        if (app->plugins.interp.lua) {
            app->plugins.interp.poll_interrupt = on_poll_interrupt;
            app->plugins.interp.poll_interrupt_user = app;
        }
        if (app->plugins.list.len == 0) app->editor.gutters.reserve_signs = false;
        prof_mark(app->plugins.interp.lua ? "plugins read" : "no plugins");
        if (app->screen.entered && app->editor.messages_said != said) {
            st = draw(app);
            if (st != CX_OK) return ERR(err, st, "cannot draw");
        }
    }

    if (!app->screen.entered && !windows_loading(&app->editor)) {
        st = draw(app);
        if (st != CX_OK) return ERR(err, st, "cannot draw the first frame");
    }

    TRY(loop_run(app->loop));
    if (app->failure != CX_OK) return ERR(err, app->failure, "the session ended on an error");
    return CX_OK;
}

// Puts the terminal back, whatever state the session reached, closes the
// undo logs (an end asked for from outside leaves those of unsaved buffers
// to be asked about: editor/undo_log.h), and writes what the log has kept
// since the last frame.
static void stop_editor(App *app) {
    if (app->watchdog) watchdog_stop(app->watchdog);
    if (app->shutdown) shutdown_watch_stop(app->shutdown);
    recovery_disarm(&app->recovery);
    if (app->input) tty_input_stop(app->input);
    if (app->plugins.interp.lua) {
        if (!app->ended_from_outside) plugins_before_quit(&app->plugins);
        plugins_destroy(&app->plugins);
    }
    if (app->editor_ready) {
        isize i;
        app->editor.wake = NULL;
        for (i = 0; i < app->editor.buffer_count; i++) {
            if (app->editor.buffers[i]->doc.load) {
                file_load_cancel(app->editor.buffers[i]->doc.load);
                app->editor.buffers[i]->doc.load = NULL;
            }
        }
    }
    if (app->loop) {
        language_servers_quit(&app->editor);
        loop_destroy(app->loop);
    }
    if (app->editor_ready) undo_log_end(&app->editor, !app->ended_from_outside);
    if (app->editor_ready) editor_log_flush(&app->editor);
    if (app->screen_ready) screen_leave(&app->screen);
    tty_raw_leave(&app->tty);
}

// ---------------------------------------------------------------------------
// celix --grammar: installing grammars from the command line
// ---------------------------------------------------------------------------

// The languages to do, one after another, and how it has gone so far.
typedef struct GrammarRun {
    App *app;
    GrammarInstall install;
    Language **todo;
    isize count;
    isize next;
    int what;
    int failed;
    Str runtime;
} GrammarRun;

static void grammar_run_next(GrammarRun *run);

static void grammar_run_done(void *user, Language *language, Status st, const char *message) {
    GrammarRun *run = user;
    (void)language;
    printf("  %s\n", message);
    fflush(stdout);
    if (st != CX_OK) run->failed++;
    grammar_run_next(run);
}

// Starts the next language. When there is none, nothing is left for the
// loop to wait for, and it ends.
static void grammar_run_next(GrammarRun *run) {
    while (run->next < run->count) {
        Language *language = run->todo[run->next++];
        Status st = grammar_install_start(&run->install, run->app->loop,
                                          &run->app->editor.languages, language, run->runtime,
                                          (Str){0}, run->what, grammar_run_done, run);
        if (st == CX_OK) return; // its end, already come or still to, starts the one after
        printf("  %s: %s\n", language->name, status_name(st));
        run->failed++;
    }
}

static Status run_grammar_command(App *app, Err *err) {
    static GrammarRun run; // zero-initialised, and off the stack
    Languages *languages = &app->editor.languages;
    Str verb = app->opt.grammar, parent, sources;
    DirList fetched = {0};
    isize i;
    Status st;

    if (str_eq(verb, S("fetch"))) {
        run.what = GRAMMAR_FETCH;
    } else if (str_eq(verb, S("build"))) {
        run.what = GRAMMAR_BUILD;
    } else if (str_eq(verb, S("install"))) {
        run.what = GRAMMAR_FETCH | GRAMMAR_BUILD;
    } else {
        return ERR(err, CX_ERR_INVALID_ARG, "--grammar takes fetch, build or install, not '%.*s'",
                   (int)verb.len, (const char *)verb.ptr);
    }
    TRY(editor_init(&app->editor, &app->perm, &app->scratch, err));
    st = editor_find_runtime(&app->editor);
    run.runtime = editor_install_dir(&app->editor);
    if (st != CX_OK || run.runtime.len == 0) {
        return ERR(err, CX_ERR_NOT_FOUND, "no runtime directory could be found to install into");
    }
    if (app->editor.languages_report.problems > 0) {
        printf("languages.toml: %s\n", app->editor.languages_report.first);
    }
    // The directory the runtime directory goes in may not be there yet.
    parent = path_dir(run.runtime);
    st = parent.len > 0 ? dir_create(&app->scratch, parent) : CX_OK;
    if (st != CX_OK && st != CX_ERR_EXISTS && !dir_exists(&app->scratch, parent)) {
        return ERR(err, st, "cannot make '%.*s'", (int)parent.len, (const char *)parent.ptr);
    }

    // The languages named; or with none named, every one there is
    // something to do for: to fetch, those the list gives a source for;
    // to build, those whose source has been fetched.
    run.app = app;
    run.todo = ARENA_ARRAY(&app->perm, Language *, languages->count + app->opt.file_count + 1);
    if (!run.todo) return ERR(err, CX_ERR_OOM, "out of memory");
    TRY(path_join(&app->perm, run.runtime, S("grammars/sources"), &sources));
    for (i = 0; i < app->opt.file_count; i++) {
        const char *name = app->opt.files[i];
        Language *language = languages_by_name(languages, str_from_cstr(name));
        if (!language) return ERR(err, CX_ERR_NOT_FOUND, "celix knows no language called '%s'", name);
        run.todo[run.count++] = language;
    }
    if (app->opt.file_count == 0 && !(run.what & GRAMMAR_FETCH) &&
        dir_read(&app->scratch, sources, &fetched, NULL) != CX_OK) {
        fetched = (DirList){0};
    }
    for (i = 0; app->opt.file_count == 0 && i < languages->count; i++) {
        Language *language = &languages->items[i];
        Str name = str_from_cstr(language->name);
        bool wanted;
        isize e;
        if (language->path[0] && !language->source[0]) {
            wanted = (run.what & GRAMMAR_BUILD) != 0;
        } else if (run.what & GRAMMAR_FETCH) {
            wanted = language->source[0] != 0;
        } else {
            wanted = false;
            for (e = 0; e < fetched.len && !wanted; e++) {
                Str entry = fetched.items[e].name;
                wanted = str_eq(entry, name) ||
                         (str_starts_with(entry, name) && entry.ptr[name.len] == '@');
            }
        }
        if (wanted) run.todo[run.count++] = language;
    }
    if (run.count == 0) {
        printf("nothing to %.*s%s\n", (int)verb.len, (const char *)verb.ptr,
               run.what == GRAMMAR_BUILD ? ": no grammar has been fetched" : "");
        return CX_OK;
    }
    printf("grammars are installed into %.*s\n", (int)run.runtime.len, (const char *)run.runtime.ptr);

    TRY(loop_create(&app->perm, &app->loop, err));
    grammar_run_next(&run);
    st = loop_run(app->loop);
    grammar_install_destroy(&run.install);
    editor_destroy(&app->editor);
    loop_destroy(app->loop);
    app->loop = NULL;
    if (st == CX_OK && run.failed > 0) {
        return ERR(err, CX_ERR_IO, "%d of %d could not be done", run.failed, (int)run.count);
    }
    return st;
}

// ---------------------------------------------------------------------------
// celix --plugin: installing plugins from the command line
// ---------------------------------------------------------------------------

typedef struct PluginRun {
    PluginInstall install;
    isize failed;
    isize count;
} PluginRun;

static void plugin_run_each(void *user, Plugin *plugin, Status st, const char *message) {
    PluginRun *run = user;
    printf("  %s: %s\n", plugin->name, message);
    fflush(stdout);
    if (st != CX_OK) run->failed++;
}

static Status run_plugin_command(App *app, Err *err) {
    static PluginRun run; // zero-initialised, and off the stack
    Str verb = app->opt.plugin;
    Plugin **todo;
    isize i;
    Status st;

    run = (PluginRun){0};
    if (!str_eq(verb, S("install"))) {
        return ERR(err, CX_ERR_INVALID_ARG, "--plugin takes install, not '%.*s'", (int)verb.len,
                   (const char *)verb.ptr);
    }
    TRY(editor_init(&app->editor, &app->perm, &app->scratch, err));
    st = editor_load_config(&app->editor, app->opt.config, err);
    if (st == CX_OK) st = plugins_start(&app->plugins, &app->editor, &app->perm, NULL, err);
    if (st != CX_OK) {
        plugins_destroy(&app->plugins);
        editor_destroy(&app->editor);
        return st;
    }
    if (!app->plugins.interp.lua) {
        printf("no plugins directory found\n");
        editor_destroy(&app->editor);
        return CX_OK;
    }

    todo = ARENA_ARRAY(&app->perm, Plugin *, app->plugins.list.len + app->opt.file_count + 1);
    if (!todo) {
        plugins_destroy(&app->plugins);
        editor_destroy(&app->editor);
        return ERR(err, CX_ERR_OOM, "out of memory");
    }
    for (i = 0; i < app->opt.file_count; i++) {
        Str wanted = str_from_cstr(app->opt.files[i]);
        Plugin *found = NULL;
        isize k;
        for (k = 0; k < app->plugins.list.len && !found; k++) {
            if (str_eq(str_from_cstr(app->plugins.list.items[k]->name), wanted)) {
                found = app->plugins.list.items[k];
            }
        }
        if (!found) {
            plugins_destroy(&app->plugins);
            editor_destroy(&app->editor);
            return ERR(err, CX_ERR_NOT_FOUND, "no plugin called '%s'", app->opt.files[i]);
        }
        if (found->source.len == 0) {
            plugins_destroy(&app->plugins);
            editor_destroy(&app->editor);
            return ERR(err, CX_ERR_INVALID_ARG, "plugin '%s' has no git source to install",
                       app->opt.files[i]);
        }
        todo[run.count++] = found;
    }
    for (i = 0; app->opt.file_count == 0 && i < app->plugins.list.len; i++) {
        Plugin *plugin = app->plugins.list.items[i];
        if (plugin->source.len > 0 && plugin->state != PLUGIN_DISABLED) {
            todo[run.count++] = plugin;
        }
    }
    if (run.count == 0) {
        printf("nothing to install: no plugins with a git source\n");
        plugins_destroy(&app->plugins);
        editor_destroy(&app->editor);
        return CX_OK;
    }
    if (app->plugins.paths.installed.len > 0) {
        printf("plugins are installed into %.*s\n", (int)app->plugins.paths.installed.len,
               (const char *)app->plugins.paths.installed.ptr);
    }

    st = loop_create(&app->perm, &app->loop, err);
    if (st == CX_OK) {
        st = plugin_install_start(&run.install, app->loop, &app->plugins, todo, run.count,
                                  plugin_run_each, NULL, &run);
        if (st == CX_OK) st = loop_run(app->loop);
        plugin_install_destroy(&run.install);
    }
    plugins_destroy(&app->plugins);
    editor_destroy(&app->editor);
    if (app->loop) {
        loop_destroy(app->loop);
        app->loop = NULL;
    }
    if (st == CX_OK && run.failed > 0) {
        return ERR(err, CX_ERR_IO, "%d of %d could not be installed", (int)run.failed,
                   (int)run.count);
    }
    return st;
}

static Status app_run(App *app, Err *err) {
    Status st;

    if (app->opt.grammar.len > 0) return run_grammar_command(app, err);
    if (app->opt.plugin.len > 0) return run_plugin_command(app, err);
    if (app->opt.settings || app->opt.keys) {
        // The references describe what celix starts with, so no configuration is read.
        StrBuf text;
        TRY(editor_init(&app->editor, &app->perm, &app->scratch, err));
        strbuf_init(&text, &app->perm);
        st = app->opt.settings ? config_settings_reference(&app->editor, &app->scratch, &text)
                               : CX_OK;
        if (st == CX_OK && app->opt.keys) st = key_reference(&app->editor, &app->scratch, &text);
        if (st != CX_OK) return ERR(err, st, "cannot write the reference");
        if (fwrite(text.ptr, 1, (usize)text.len, stdout) != (usize)text.len || fflush(stdout) != 0) {
            return ERR(err, CX_ERR_IO, "cannot write to standard output");
        }
        editor_destroy(&app->editor);
        return CX_OK;
    }
    if (app->opt.health) return run_health(app, err);

    // The event loop's one-time setup is slow, so it starts now on another
    // thread while this one gets the first frame on screen without it.
    loop_warmup_start(&app->loop_warmup);
    prof_mark("loop warm-up started");

    st = start_editor(app, err);
    if (st == CX_OK && !app->opt.exit_when_ready) st = run_editor(app, err);
    stop_editor(app);
    prof_mark("terminal restored");
    // A session joined it when it made its loop; one that stopped before that
    // must not let the process end under a thread still inside the library.
    loop_warmup_finish(&app->loop_warmup);
    return st;
}

int main(int argc, char **argv) {
    static App app; // zero-initialised, and off the stack
    Status st;

    prof_mark("main");

    st = arena_init(&app.perm, GB(1));
    if (st == CX_OK) st = arena_init(&app.scratch, GB(1));
    if (st != CX_OK) {
        fprintf(stderr, "celix: cannot reserve memory: %s\n", status_name(st));
        return 1;
    }
    prof_mark("arenas ready");

    st = os_args(&app.perm, &argc, &argv, &app.err);
    if (st == CX_OK) st = args_parse(argc, argv, &app.opt, &app.err);
    if (st != CX_OK) {
        fprintf(stderr, "celix: %s\n", app.err.msg);
        return 2;
    }
    if (app.opt.help) {
        print_help();
        return 0;
    }
    if (app.opt.version) {
        puts("celix " CELIX_VERSION);
        return 0;
    }

    st = app_run(&app, &app.err);
    if (st != CX_OK) {
        fprintf(stderr, "celix: %s%s%s\n", app.err.msg, app.err.msg[0] ? ": " : "", status_name(st));
    }
    if (app.opt.startup_time) prof_startup_report(stderr);
    // Memory is deliberately not released: the OS reclaims the address
    // space faster than we can, and exit time is part of startup time.
    return st == CX_OK ? app.editor.exit_code : 1;
}
