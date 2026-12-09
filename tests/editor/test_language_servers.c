// Language servers in the editor: the stand-in server (tests/lsp_server.c)
// named in a languages.toml made here, for files of a language made up for
// the test, so that no real server on the machine is ever started.
#include "editor/language_servers.h"

#include "core/str.h"
#include "platform/file.h"

#include "editor_fixture.h"

#define RUNTIME "celix_lsp_runtime"
#define PROBE "celix_lsp_probe.stand"
#define PATIENCE_MS 20000

typedef struct Waiting {
    Loop *loop;
    int wakes;
} Waiting;

static void on_wake(void *user) {
    Waiting *w = user;
    w->wakes++;
    loop_stop(w->loop);
}

typedef bool (*Condition)(Fixture *f);

// Runs the loop, drawing a frame after each wake as the application does,
// until `done` holds. False if it never did.
static bool await(Fixture *f, Waiting *w, Condition done) {
    TestTimeout limit;
    Grid g;
    ViewCursor cursor = {0, 0, false};
    if (!test_timeout_start(&limit, w->loop, PATIENCE_MS)) return false;
    // A frame first, as after any key: that is when servers are told.
    if (!draw(f, &g, &cursor)) return false;
    while (!done(f) && !limit.expired) {
        if (loop_run(w->loop) != CX_OK || !draw(f, &g, &cursor)) break;
    }
    test_timeout_cancel(&limit);
    return done(f);
}

static LspState state(Fixture *f) {
    LanguageServer *s = f->ed.buffer->server.server;
    return s ? s->client.state : LSP_STOPPED;
}

static bool is_ready(Fixture *f) {
    return state(f) == LSP_READY;
}
static bool is_stopped(Fixture *f) {
    return state(f) == LSP_STOPPED;
}
static bool has_two_diagnostics(Fixture *f) {
    return f->ed.doc->diagnostics.count == 2;
}
static bool has_changed_diagnostic(Fixture *f) {
    const Diagnostics *d = &f->ed.doc->diagnostics;
    return d->count == 1 && str_starts_with(d->items[0].message, S("v"));
}
static bool has_third_version(Fixture *f) {
    const Diagnostics *d = &f->ed.doc->diagnostics;
    return d->count == 1 && str_starts_with(d->items[0].message, S("v3"));
}
static bool on_line_seven(Fixture *f) {
    Range r = selection_primary(&f->ed.doc->selection);
    return rope_byte_to_line(f->ed.doc->text, range_from(r)) == 7;
}
// The line the next wait is for the cursor to reach.
static isize wanted_line;
static bool on_wanted_line(Fixture *f) {
    Range r = selection_primary(&f->ed.doc->selection);
    return rope_byte_to_line(f->ed.doc->text, range_from(r)) == wanted_line;
}
static isize questions_waiting(Fixture *f) {
    isize i, n = 0;
    for (i = 0; i < LANGUAGE_SERVERS_QUESTIONS_MAX; i++) {
        n += f->ed.language_servers.questions[i].ed != NULL;
    }
    return n;
}
static bool one_question_waits(Fixture *f) {
    return questions_waiting(f) == 1;
}
static bool no_question_waits(Fixture *f) {
    return questions_waiting(f) == 0;
}
static bool in_picker(Fixture *f) {
    return f->ed.mode == MODE_PICKER;
}
static bool has_message(Fixture *f) {
    return f->ed.message[0] != 0;
}

static bool write_runtime(Fixture *f, const char *server_line) {
    StrBuf toml;
    Status st = dir_create(&f->check, S(RUNTIME));
    if (st != CX_OK && st != CX_ERR_EXISTS) return false;
    strbuf_init(&toml, &f->check);
    if (strbuf_appendf(&toml, "[stand]\nfile-types = [\"stand\"]\n%s\n", server_line) != CX_OK) {
        return false;
    }
    return test_write_file(&f->check, S(RUNTIME "/languages.toml"), strbuf_str(&toml));
}

static const char *const FILES[] = {RUNTIME "/", RUNTIME "/languages.toml=", PROBE "="};

// Opens the probe file in an editor with a loop and the made-up language.
static bool open_probe(Fixture *f, Waiting *w, const char *server_line) {
    if (!fixture_start(f)) return false;
    editor_resize(&f->ed, 90, 10);
    CHECK(write_runtime(f, server_line));
    CHECK(test_write_file(&f->check, S(PROBE), S("int a;\nint b;\nint c;\n4\n5\n6\n7 seven\n8\n")));
    if (!fixture_attach_loop(f, on_wake, w)) return false;
    w->loop = f->loop;
    CHECK(editor_add_runtime_dir(&f->ed, S(RUNTIME)) == CX_OK);
    command(f, "o " PROBE);
    return true;
}

static void close_probe(Fixture *f) {
    CHECK(test_remove_tree(&f->check, FILES, ARRAY_COUNT(FILES)));
    fixture_end(f); // ends the server
}

static void test_language_servers_conversation(void) {
    static Fixture f; // too big for the stack
    Waiting w = {0};
    Grid g;
    ViewCursor cursor = {0, 0, false};
    const Diagnostics *d;
    char server[600];

    snprintf(server, sizeof server, "language-server = ['%s', 'good']", TEST_LSP_SERVER_PATH);
    if (!open_probe(&f, &w, server)) return;
    // Off unless the application turns them on: nothing is started.
    CHECK(draw(&f, &g, &cursor) && f.ed.buffer->server.server == NULL && f.ed.doc->syntax.language);
    f.ed.use_language_servers = true;

    // Shown, so started; the status line says it is on its way.
    CHECK(draw(&f, &g, &cursor) && state(&f) == LSP_STARTING);
    CHECK(row_has(&g, 8, "test_lsp_server") && row_has(&g, 8, "starting"));
    // Ready, then opened in it, then told what is wrong.
    CHECK(await(&f, &w, is_ready));
    CHECK(await(&f, &w, has_two_diagnostics));
    CHECK(draw(&f, &g, &cursor));
    d = &f.ed.doc->diagnostics;
    CHECK(d->items[0].from == 0 && d->items[0].to == 1 && d->items[0].severity == DIAGNOSTIC_ERROR);
    CHECK(d->items[1].from == 9 && d->items[1].to == 12 &&
          d->items[1].severity == DIAGNOSTIC_WARNING);
    CHECK(str_eq(d->items[1].message, S("opened as stand")));
    // Counted in the status line, marked in the gutter, underlined, and
    // with the cursor on one, said in the message line.
    CHECK(row_has(&g, 8, "E1 W1"));
    CHECK(style_eq(grid_cell_const(&g, 0, 0)->style, f.ed.theme.diagnostic[DIAGNOSTIC_ERROR]));
    CHECK(style_eq(grid_cell_const(&g, 0, 1)->style, f.ed.theme.diagnostic[DIAGNOSTIC_WARNING]));
    CHECK(str_eq(grid_cell_text(&g, grid_cell_const(&g, 0, 2)), S(" "))); // nothing said of line 3
    CHECK((grid_cell_const(&g, 5 + 3, 1)->style.attrs & ATTR_UNDERLINE) != 0); // "b" of "int b"
    CHECK((grid_cell_const(&g, 5 + 1, 1)->style.attrs & ATTR_UNDERLINE) == 0);
    f.ed.message[0] = 0; // (the hint that a grammar can be had)
    CHECK(draw(&f, &g, &cursor) && row_has(&g, 9, "caf\xC3\xA9 \"q\""));
    // All of them, to choose from.
    press(&f, "space d");
    CHECK(f.ed.mode == MODE_PICKER && f.ed.picker.count == 2);
    CHECK(str_eq(f.ed.picker.items[1].text, S("2:3 warning opened as stand")));
    press(&f, "down enter");
    CHECK(f.ed.mode == MODE_NORMAL && sel_is(&f, "9-12"));
    press(&f, "g g");

    // To the next, and its words with who said them.
    press(&f, "] d");
    CHECK(sel_is(&f, "9-12") && draw(&f, &g, &cursor) &&
          row_has(&g, 9, "stand-in: opened as stand"));
    press(&f, "] d");
    CHECK(sel_is(&f, "0-1"));
    press(&f, "[ d");
    CHECK(sel_is(&f, "9-12"));
    press(&f, "[ D");
    CHECK(sel_is(&f, "0-1"));
    press(&f, "] D");
    CHECK(sel_is(&f, "9-12"));

    // An edit: what was said moves with the text at once, and the server is
    // told of it as a change before the next frame.
    press(&f, "g g i");
    type(&f, "X");
    press(&f, "esc");
    CHECK(d->items[1].from == 10 && d->items[1].to == 13);
    CHECK(await(&f, &w, has_changed_diagnostic));
    CHECK(str_eq(d->items[0].message, S("v2 change [X]")) && d->items[0].from == 0);
    // Typed in several places at once: still changes, and the right ones.
    press(&f, "g g C C");
    press(&f, "i");
    type(&f, "Y");
    press(&f, "esc , g g");
    CHECK(await(&f, &w, has_third_version) && f.ed.buffer->server.version == 3);
    CHECK(str_starts_with(d->items[0].message, S("v3 change [Y]")));
    // The last of the three places, told first so that the others are
    // still where the server expects them: line 3, after "YXint a;" and
    // "Yint b;".
    CHECK(d->items[0].from == 17);

    // Go to definition: the stand-in says line 7, at the column asked from.
    press(&f, "j l");
    press(&f, "g d");
    CHECK(await(&f, &w, on_line_seven));
    {
        Range r = selection_primary(&f.ed.doc->selection);
        Rope text = f.ed.doc->text;
        // Column 1 was asked from; line 8 ("8") is one character long, so
        // that is its end.
        CHECK(range_from(r) - rope_line_to_byte(text, 7) == 1);
    }
    // Back where it came from.
    press(&f, "C-o");
    CHECK(rope_byte_to_line(f.ed.doc->text, selection_primary(&f.ed.doc->selection).head) == 1);
    // Several places: offered in a picker, shown relative to where the
    // editor works when they are inside it.
    press(&f, "j g d");
    CHECK(await(&f, &w, in_picker) && f.ed.picker.count == 2);
    // A place in a file that is open is shown with its line.
    CHECK(f.ed.picker.count == 2 && str_eq(f.ed.picker.items[0].text, S(PROBE ":5:1: 5")));
    CHECK(f.ed.picker.items[1].text.ptr[f.ed.picker.items[1].text.len - 1] == '2');
    press(&f, "enter");
    CHECK(f.ed.mode == MODE_NORMAL &&
          rope_byte_to_line(f.ed.doc->text, range_from(selection_primary(&f.ed.doc->selection))) ==
              4);

    // The other questions about places, each on its own key. The stand-in
    // answers each with a line of its own: where it is declared, its
    // type, what implements it.
    press(&f, "g g g D");
    wanted_line = 2;
    CHECK(await(&f, &w, on_wanted_line));
    press(&f, "g y");
    wanted_line = 3;
    CHECK(await(&f, &w, on_wanted_line));
    press(&f, "g i");
    wanted_line = 4;
    CHECK(await(&f, &w, on_wanted_line) && questions_waiting(&f) == 0);
    // Where it is used: several places, so a picker.
    press(&f, "g r");
    CHECK(await(&f, &w, in_picker) && f.ed.picker.count == 4);
    CHECK(str_eq(str_from_cstr(f.ed.picker.title), S("References")));
    CHECK(str_eq(f.ed.picker.items[0].text, S(PROBE ":1:5: YXint a;")));
    CHECK(str_eq(f.ed.picker.items[1].text, S(PROBE ":2:5: Yint b;")));
    press(&f, "down enter");
    CHECK(f.ed.mode == MODE_NORMAL && sel_is(&f, "13-14"));

    // Saving tells it; the stand-in has something to say about that.
    command(&f, "w");
    CHECK(message_text(&f, "Wrote"));
    f.ed.message[0] = 0;
    CHECK(await(&f, &w, has_message));
    CHECK(message_text(&f, "saved badly") && f.ed.message_is_error);

    // Stopped, it is gone and what it said with it; restarted, it says it again.
    command(&f, "lsp-stop");
    CHECK(message_text(&f, "Stopping"));
    CHECK(await(&f, &w, is_stopped));
    CHECK(draw(&f, &g, &cursor) && d->count == 0 && row_has(&g, 8, "stopped"));
    press(&f, "g d");
    CHECK(message_text(&f, "is not running"));
    command(&f, "lsp-restart");
    CHECK(await(&f, &w, is_ready) && await(&f, &w, has_two_diagnostics));
    CHECK(f.ed.buffer->server.server->generation == 2 && f.ed.buffer->server.version == 1);

    // A buffer closed is closed in the server too: no more is heard of it.
    command(&f, "bc!");
    CHECK(f.ed.buffer_count == 1 && f.ed.buffer->server.server == NULL);
    CHECK(draw(&f, &g, &cursor) && f.ed.doc->diagnostics.count == 0);

    close_probe(&f);
}

// Answers that come late: the stand-in keeps each back until the editor
// next says something to it.
static void test_language_servers_late(void) {
    static Fixture f;
    Waiting w = {0};
    char server[600];

    snprintf(server, sizeof server, "language-server = ['%s', 'slow']", TEST_LSP_SERVER_PATH);
    if (!open_probe(&f, &w, server)) return;
    f.ed.use_language_servers = true;
    CHECK(await(&f, &w, is_ready) && await(&f, &w, has_two_diagnostics));

    // Asked from the second line, where the answer is "line 8"; then
    // typed on. Telling the server of the change brings the answer, which
    // is about text that is no more: the cursor stays.
    press(&f, "j g d");
    CHECK(questions_waiting(&f) == 1);
    press(&f, "i");
    type(&f, "X");
    press(&f, "esc");
    CHECK(await(&f, &w, has_changed_diagnostic));
    CHECK(questions_waiting(&f) == 0 && !on_line_seven(&f) && f.ed.mode == MODE_NORMAL);

    // Asked twice: the second question brings the first answer, which
    // nobody is waiting for any more. The second answer is acted on.
    press(&f, "g d");
    press(&f, "g D");
    CHECK(questions_waiting(&f) == 2);
    CHECK(await(&f, &w, one_question_waits) && !on_line_seven(&f));
    command(&f, "w");
    wanted_line = 2;
    CHECK(await(&f, &w, on_wanted_line) && questions_waiting(&f) == 0);
    close_probe(&f);
}

// An answer goes to the window that asked, even when another is being edited
// by then, and is dropped if that window has closed.
static void test_language_servers_windows(void) {
    static Fixture f;
    Waiting w = {0};
    Window *asker;
    char server[600];

    snprintf(server, sizeof server, "language-server = ['%s', 'slow']", TEST_LSP_SERVER_PATH);
    if (!open_probe(&f, &w, server)) return;
    editor_resize(&f.ed, 90, 24);
    f.ed.use_language_servers = true;
    CHECK(await(&f, &w, is_ready) && await(&f, &w, has_two_diagnostics));

    // Saving tells the server something, which brings the answer.
    press(&f, "j g d");
    asker = f.ed.window;
    press(&f, "C-w v");
    command(&f, "w");
    CHECK(await(&f, &w, no_question_waits));
    CHECK(f.ed.window != asker && !on_line_seven(&f) && f.ed.mode == MODE_NORMAL);
    press(&f, "C-w w");
    CHECK(f.ed.window == asker && on_line_seven(&f));

    press(&f, "g g j g d C-w q");
    CHECK(f.ed.layout.window_count == 1);
    command(&f, "w");
    CHECK(await(&f, &w, no_question_waits) && !on_line_seven(&f));
    close_probe(&f);
}

static void test_language_servers_missing(void) {
    static Fixture f;
    Waiting w = {0};
    Grid g;
    ViewCursor cursor = {0, 0, false};

    if (!open_probe(&f, &w, "language-server = ['celix-no-such-server']")) return;
    f.ed.use_language_servers = true;
    // Not there: said once, and not tried again at every frame.
    f.ed.message[0] = 0;
    CHECK(draw(&f, &g, &cursor) && message_text(&f, "celix-no-such-server is not installed"));
    CHECK(f.ed.buffer->server.server && f.ed.buffer->server.server->start_failed);
    f.ed.message[0] = 0;
    CHECK(draw(&f, &g, &cursor) && f.ed.message[0] == 0 && row_has(&g, 8, "not started"));
    press(&f, "g d");
    CHECK(message_text(&f, "celix-no-such-server"));
    // Asked to, it tries again (and fails again, saying so).
    f.ed.message[0] = 0;
    command(&f, "lsp-restart");
    CHECK(message_text(&f, "not installed"));
    close_probe(&f);
}

static void test_language_servers_none(void) {
    static Fixture f;
    // A file of no language, and no loop: the commands say why not.
    if (!start_with(&f, "plain\n")) return;
    press(&f, "g d");
    CHECK(message_text(&f, "not available"));
    press(&f, "] d");
    CHECK(message_text(&f, "Nothing is said to be wrong"));
    command(&f, "lsp-restart");
    CHECK(message_text(&f, "not available"));
    fixture_end(&f);
}

void test_language_servers(void) {
    test_language_servers_none();
    test_language_servers_missing();
    test_language_servers_conversation();
    test_language_servers_late();
    test_language_servers_windows();
}
