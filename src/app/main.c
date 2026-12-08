#include <stdio.h>

#include "base/base.h"
#include "core/input.h"
#include "core/path.h"
#include "core/str.h"
#include "editor/editor.h"
#include "editor/health.h"
#include "mem/arena.h"
#include "platform/file.h"
#include "platform/loop.h"
#include "platform/os.h"
#include "platform/tty.h"
#include "prof/prof.h"
#include "term/screen.h"

#ifndef CELIX_VERSION
#define CELIX_VERSION "0.0.0-dev"
#endif

// How long a lone ESC waits for the rest of an escape sequence before it is
// taken to be the Escape key.
#define ESCAPE_WAIT_MS 25

typedef struct Options {
    bool help;
    bool version;
    bool health;
    bool startup_time;
    bool exit_when_ready; // for benchmarks: stop once the first frame is up
    Str grammar;          // --grammar's verb: fetch, build or install
    char **files;         // the files to open (or with --grammar, the languages)
    int file_count;
    Str config;           // a configuration file to use instead of the usual one
} Options;

// The whole program hangs off this one struct.
typedef struct App {
    Arena perm;    // lives for the whole session
    Arena scratch; // reset before every key and every frame
    Options opt;
    Err err;

    Health health;
    LoopWarmup loop_warmup;
    Loop *loop;

    TtyState tty;
    TtyInput *input;
    InputParser parser;
    LoopTimer *escape_timer;
    u64 last_input_ms;

    Screen screen;
    Editor editor;
    bool editor_ready;
    bool screen_ready;
    Status failure; // something went wrong inside a callback
} App;

// The names of files to open are gathered at the front of `argv` itself,
// in order, as they are found; `out->files` points there.
static Status parse_args(int argc, char **argv, Options *out, Err *err) {
    int i;
    *out = (Options){0};
    out->files = argv + 1;
    for (i = 1; i < argc; i++) {
        const char *arg = argv[i];
        if (strcmp(arg, "--help") == 0 || strcmp(arg, "-h") == 0) {
            out->help = true;
        } else if (strcmp(arg, "--version") == 0 || strcmp(arg, "-V") == 0) {
            out->version = true;
        } else if (strcmp(arg, "--health") == 0) {
            out->health = true;
        } else if (strcmp(arg, "--startup-time") == 0) {
            out->startup_time = true;
        } else if (strcmp(arg, "--grammar") == 0) {
            if (i + 1 >= argc) return ERR(err, CX_ERR_INVALID_ARG, "%s needs fetch, build or install", arg);
            i++;
            out->grammar = str_from_cstr(argv[i]);
        } else if (strcmp(arg, "--exit-when-ready") == 0) {
            out->exit_when_ready = true;
        } else if (strcmp(arg, "--config") == 0 || strcmp(arg, "-c") == 0) {
            if (i + 1 >= argc) return ERR(err, CX_ERR_INVALID_ARG, "%s needs a file name", arg);
            i++;
            out->config = str_from_cstr(argv[i]);
        } else if (arg[0] == '-' && arg[1] != 0) {
            return ERR(err, CX_ERR_INVALID_ARG, "unknown option '%s' (try --help)", arg);
        } else {
            // Never ahead of `i`: what is overwritten has been read.
            out->files[out->file_count++] = argv[i];
        }
    }
    return CX_OK;
}

static void print_help(void) {
    puts("usage: celix [options] [file...]\n"
         "\n"
         "  -h, --help          show this help\n"
         "  -V, --version       show the version\n"
         "  -c, --config FILE   use FILE as the configuration instead of the usual one\n"
         "      --health        report on optional tools and on the configuration file\n"
         "      --startup-time  print a startup timing trace to stderr on exit\n"
         "\n"
         "  --grammar fetch [language...]    get the source of grammars (needs git)\n"
         "  --grammar build [language...]    build grammars that have been fetched\n"
         "                                   (needs a C compiler)\n"
         "  --grammar install [language...]  both\n"
         "                      With no language named: every one in languages.toml.");
}

// The configuration half of --health: where the file is, and everything
// that is wrong with it.
static void print_config_report(const ConfigReport *report) {
    isize i;
    printf("configuration\n");
    if (report->path.len == 0) {
        printf("  no configuration directory could be found; using the defaults\n");
        return;
    }
    printf("  file     %.*s\n", (int)report->path.len, (const char *)report->path.ptr);
    if (!report->found) {
        printf("  not present; using the defaults\n");
        return;
    }
    if (report->total == 0) {
        printf("  ok\n");
        return;
    }
    for (i = 0; i < report->len; i++) {
        const ConfigProblem *p = &report->items[i];
        if (p->line > 0) {
            printf("  line %-4d %.*s\n", (int)p->line, (int)p->text.len, (const char *)p->text.ptr);
        } else {
            printf("  %.*s\n", (int)p->text.len, (const char *)p->text.ptr);
        }
    }
    if (report->total > report->len) {
        printf("  ... and %d more\n", (int)(report->total - report->len));
    }
}

// Prints `head`, the names of the languages in `state` separated by commas
// (or `none` if there are none), and a newline. Returns how many there were.
static isize print_language_names(const Languages *languages, LanguageState state,
                                  const char *head, const char *none) {
    isize i, n = 0;
    printf("%s", head);
    for (i = 0; i < languages->count; i++) {
        if (languages->items[i].state != state) continue;
        printf("%s%s", n > 0 ? ", " : "", languages->items[i].name);
        n++;
    }
    printf("%s\n", n > 0 ? "" : none);
    return n;
}

// The syntax half of --health: where grammars are looked for, and which
// of the languages celix knows have one that loads.
static void print_syntax_report(App *app) {
    Languages *languages = &app->editor.languages;
    Err *problems;
    isize i, ready;

    printf("syntax\n");
    if (editor_find_runtime(&app->editor) != CX_OK || languages->runtime_dir_count == 0) {
        printf("  no runtime directory could be found; no syntax highlighting\n");
        return;
    }
    // In the order they are searched.
    for (i = 0; i < languages->runtime_dir_count; i++) {
        Str dir = languages->runtime_dirs[i];
        printf("  %s %.*s\n", i == 0 ? "runtime " : "        ", (int)dir.len,
               (const char *)dir.ptr);
    }
    // Every language is loaded, as opening a file of it would: the ones
    // that work on one line, then the ones that are there and do not.
    problems = ARENA_ARRAY(&app->perm, Err, languages->count + 1);
    if (!problems) {
        printf("  out of memory; the grammars were not checked\n");
        return;
    }
    for (i = 0; i < languages->count; i++) {
        Status loaded;
        problems[i] = (Err){0};
        loaded = language_load(languages, &languages->items[i], &app->scratch, &problems[i]);
        (void)loaded; // a failure is shown below, from the language's state and `problems`
    }
    ready = print_language_names(languages, LANGUAGE_READY, "  grammars ", "none installed");
    for (i = 0; i < languages->count; i++) {
        if (languages->items[i].state != LANGUAGE_BROKEN) continue;
        printf("  broken   %s: %s\n", languages->items[i].name, problems[i].msg);
    }
    // The languages known that have no grammar yet, and how to get one.
    if (ready < languages->count) {
        isize missing = print_language_names(languages, LANGUAGE_MISSING, "  missing  ", "none");
        if (missing > 0) printf("           (celix --grammar install <language> gets one)\n");
    }
    if (app->editor.languages_report.problems > 0) {
        printf("  languages.toml: %s%s\n", app->editor.languages_report.first,
               app->editor.languages_report.problems > 1 ? " (and more)" : "");
    }
    // What building a grammar would be done with.
    {
        Str compiler;
        if (grammar_install_find_compiler(&app->scratch, &compiler)) {
            printf("  compiler %.*s\n", (int)compiler.len, (const char *)compiler.ptr);
        } else {
            printf("  compiler MISSING  grammars cannot be built until a C compiler is installed\n"
                   "           (docs/INSTALL.md says how; git is needed too, see above)\n");
        }
    }
}

// The language servers of --health: for each language that names one in
// languages.toml, whether that program is there to be started.
static void print_server_report(App *app) {
    Languages *languages = &app->editor.languages;
    isize i, found = 0, named = 0;

    printf("language servers\n");
    for (i = 0; i < languages->count; i++) {
        Language *language = &languages->items[i];
        ArenaMark mark = arena_mark(&app->scratch);
        Str path, command;
        Status st;
        if (language->server_count == 0) continue;
        named++;
        st = str_join(&app->scratch, language->server, language->server_count, S(" "), &command);
        if (st != CX_OK) printf("  %-12s command line: out of memory\n", language->name);
        if (os_find_command(&app->scratch, language->server[0], &path) == CX_OK) {
            printf("  %-12s %-36.*s %.*s\n", language->name, (int)command.len,
                   (const char *)command.ptr, (int)path.len, (const char *)path.ptr);
            found++;
        } else {
            printf("  %-12s %-36.*s not installed\n", language->name, (int)command.len,
                   (const char *)command.ptr);
        }
        arena_rewind(mark);
    }
    if (named == 0) {
        printf("  none is named in languages.toml\n");
    } else if (found < named) {
        printf("  (a server is used once it is installed and on PATH: docs/INSTALL.md)\n");
    }
}

// ---------------------------------------------------------------------------
// Frames
// ---------------------------------------------------------------------------

static Status fit_to_terminal(App *app);

static Status draw(App *app) {
    TtySize size;
    ViewCursor cursor = {0, 0, false};
    Status st = CX_OK;
    PROF_ZONE("draw");
    // The terminal says when its size changes, but that word can go
    // missing (it is a signal, or on Windows a console event that not
    // every host passes on). Asking costs a few microseconds: so ask, and
    // a frame is never drawn for a size the window no longer has.
    if (tty_size(&size) == CX_OK &&
        (size.columns != app->screen.width || size.rows != app->screen.height)) {
        st = fit_to_terminal(app);
    }
    if (st == CX_OK) st = editor_render(&app->editor, screen_grid(&app->screen), &cursor);
    // The editor asks for the terminal's own cursor only where a bar is
    // wanted: in insert mode and on the command line. Elsewhere the cursor
    // is a styled cell in the frame.
    if (st == CX_OK) {
        // What the frame cannot reach is to be the theme's colour too.
        screen_set_background(&app->screen, app->editor.theme.text.bg);
        st = screen_present(&app->screen, cursor.x, cursor.y, CURSOR_BAR, cursor.visible);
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

static void handle_event(App *app, const InputEvent *e) {
    switch (e->kind) {
    case INPUT_KEY: editor_handle_key(&app->editor, e->key); break;
    case INPUT_PASTE: editor_paste_piece(&app->editor, e->text, e->paste_end); break;
    case INPUT_MOUSE:
    case INPUT_FOCUS_IN:
    case INPUT_FOCUS_OUT:
    case INPUT_REPLY:
    case INPUT_UNKNOWN: break; // not acted on yet
    }
}

static void after_input(App *app) {
    if (app->editor.quit) {
        loop_stop(app->loop);
        return;
    }
    fail(app, draw(app));
}

// The editor changed something by itself (search results came in).
static void on_editor_wake(void *user) {
    after_input(user);
}

static void on_escape_timer(void *user);

// A lone ESC is only known to be the Escape key once nothing has followed
// it for a moment. One timer, started when something is left pending.
static void arm_escape_timer(App *app) {
    Err err = {0};
    if (app->escape_timer || !input_parser_has_pending(&app->parser)) return;
    fail(app, loop_timer_start(app->loop, ESCAPE_WAIT_MS, 0, on_escape_timer, app,
                               &app->escape_timer, &err));
}

static void on_escape_timer(void *user) {
    App *app = user;
    InputEvent e;
    loop_timer_cancel(app->escape_timer);
    app->escape_timer = NULL;
    // More input may have arrived since the timer was set; wait out the
    // remainder rather than cut a sequence in two.
    if (loop_now_ms(app->loop) - app->last_input_ms < ESCAPE_WAIT_MS) {
        arm_escape_timer(app);
        return;
    }
    app->editor.now_ms = (i64)loop_now_ms(app->loop);
    while (input_parser_flush(&app->parser, &e)) handle_event(app, &e);
    after_input(app);
}

static void on_input(void *user, Str bytes) {
    App *app = user;
    InputEvent e;
    PROF_ZONE("input");
    app->last_input_ms = loop_now_ms(app->loop);
    app->editor.now_ms = (i64)app->last_input_ms;
    while (input_parser_next(&app->parser, &bytes, &e)) handle_event(app, &e);
    arm_escape_timer(app);
    // A paste changes nothing on screen until its last piece is in.
    if (!app->parser.in_paste) after_input(app);
    PROF_ZONE_END();
}

static void on_resize(void *user) {
    App *app = user;
    Status st = fit_to_terminal(app);
    if (st == CX_OK) st = draw(app);
    fail(app, st);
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

// Everything up to the first frame. Nothing here may use the event loop:
// it is still being set up on another thread (see README, Performance).
static Status start_editor(App *app, Err *err) {
    const TermModes modes = {false, false, true}; // bracketed paste only, for now
    bool have_terminal = tty_is_terminal();
    Status st;

    if (!have_terminal && !app->opt.exit_when_ready) {
        return ERR(err, CX_ERR_UNSUPPORTED, "celix needs a terminal to run in");
    }
    if (have_terminal) TRY(tty_raw_enter(&app->tty, err));
    prof_mark("terminal in raw mode");

    st = screen_init(&app->screen, detect_caps(app), modes, !have_terminal);
    if (st != CX_OK) return ERR(err, st, "cannot set up the screen");
    app->screen_ready = true;
    TRY(editor_init(&app->editor, &app->perm, &app->scratch, err));
    app->editor_ready = true;
    app->editor.use_system_clipboard = true;
    app->editor.use_language_servers = true;
    prof_mark("editor ready");
    TRY(editor_load_config(&app->editor, app->opt.config, err));
    prof_mark("configuration loaded");

    {
        int i;
        for (i = 0; i < app->opt.file_count; i++) {
            const char *name = app->opt.files[i];
            TRY(editor_open(&app->editor, str_from_cstr(name), err));
        }
        // Each was shown as it opened; the first is the one to start on.
        if (app->opt.file_count > 1) {
            TRY(editor_show_buffer(&app->editor, app->editor.buffers[0]));
        }
    }
    prof_mark("file loaded");

    st = fit_to_terminal(app);
    if (st == CX_OK) st = screen_enter(&app->screen);
    if (st == CX_OK) st = draw(app);
    if (st != CX_OK) return ERR(err, st, "cannot draw the first frame");
    prof_mark("first frame");
    return CX_OK;
}

// From the first frame until the user quits.
static Status run_editor(App *app, Err *err) {
    Status st;
    // Colour comes with the second frame: it takes a grammar loaded and
    // the text parsed, which the first frame does not wait for.
    st = editor_find_runtime(&app->editor);
    if (st == CX_OK) st = draw(app);
    if (st != CX_OK) return ERR(err, st, "cannot draw");
    prof_mark("frame with syntax");

    loop_warmup_finish(&app->loop_warmup);
    prof_mark("loop warm-up finished");
    TRY(loop_create(&app->perm, &app->loop, err));
    editor_attach_loop(&app->editor, app->loop, on_editor_wake, app);
    input_parser_init(&app->parser);
    TRY(tty_input_start(app->loop, &app->perm, on_input, on_resize, app, &app->input, err));
    prof_mark("reading input");

    TRY(loop_run(app->loop));
    if (app->failure != CX_OK) return ERR(err, app->failure, "the session ended on an error");
    return CX_OK;
}

// Puts the terminal back, whatever state the session reached.
static void stop_editor(App *app) {
    if (app->input) tty_input_stop(app->input);
    if (app->loop) loop_destroy(app->loop);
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
        Status st = grammar_install_start(&run->install, run->app->loop, language, run->runtime,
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
    for (i = 0; app->opt.file_count == 0 && i < languages->count; i++) {
        Language *language = &languages->items[i];
        Str source_dir;
        if (run.what & GRAMMAR_FETCH) {
            if (!language->source[0]) continue;
        } else {
            TRY(path_join(&app->scratch, sources,
                          str_from_cstr(language->name),
                          &source_dir));
            if (!dir_exists(&app->scratch, source_dir)) continue;
        }
        run.todo[run.count++] = language;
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

static Status app_run(App *app, Err *err) {
    Status st;

    if (app->opt.grammar.len > 0) return run_grammar_command(app, err);
    if (app->opt.health) {
        st = health_probe(&app->health, &app->perm, &app->scratch);
        if (st != CX_OK) return ERR(err, st, "health probe failed");
        prof_mark("health probed");
        health_print(&app->health, stdout);
        // The configuration is checked by loading it exactly as the editor
        // would, into an editor that never starts.
        TRY(editor_init(&app->editor, &app->perm, &app->scratch, err));
        TRY(editor_load_config(&app->editor, app->opt.config, err));
        print_config_report(&app->editor.config);
        print_syntax_report(app);
        print_server_report(app);
        // Unlike a session, this one is torn down: it is not in a hurry,
        // and the grammars it loaded are not memory the system reclaims
        // unseen by a leak checker.
        editor_destroy(&app->editor);
        return CX_OK;
    }

    // The event loop's one-time setup is slow, so it starts now on another
    // thread while this one gets the first frame on screen without it.
    loop_warmup_start(&app->loop_warmup);
    prof_mark("loop warm-up started");

    st = start_editor(app, err);
    if (st == CX_OK && !app->opt.exit_when_ready) st = run_editor(app, err);
    stop_editor(app);
    prof_mark("terminal restored");
    return st;
}

int main(int argc, char **argv) {
    static App app; // zero-initialised, and off the stack
    Status st;

    prof_mark("main");

    st = parse_args(argc, argv, &app.opt, &app.err);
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

    st = arena_init(&app.perm, GB(1));
    if (st == CX_OK) st = arena_init(&app.scratch, GB(1));
    if (st != CX_OK) {
        fprintf(stderr, "celix: cannot reserve memory: %s\n", status_name(st));
        return 1;
    }
    prof_mark("arenas ready");

    st = app_run(&app, &app.err);
    if (st != CX_OK) {
        fprintf(stderr, "celix: %s%s%s\n", app.err.msg, app.err.msg[0] ? ": " : "", status_name(st));
    }
    if (app.opt.startup_time) prof_startup_report(stderr);
    // Memory is deliberately not released: the OS reclaims the address
    // space faster than we can, and exit time is part of startup time.
    return st == CX_OK ? 0 : 1;
}
