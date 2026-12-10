// Language servers in the editor: the stand-in server (tests/lsp_server.c)
// named in a languages.toml made here, for files of a language made up for
// the test, so that no real server on the machine is ever started.
#include "editor/language_servers.h"

#include "core/path.h"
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

// Runs the loop, drawing a frame after each turn, until `done` holds. False
// if it never did. A turn at a time, not until a wake, since what is waited
// for may be something the editor rightly does not wake for (an answer
// dropped).
static bool await(Fixture *f, Waiting *w, Condition done) {
    TestTimeout limit;
    Grid g;
    ViewCursor cursor = {0, 0, false};
    if (!test_timeout_start(&limit, w->loop, PATIENCE_MS)) return false;
    // A frame first, as after any key: that is when servers are told.
    if (!draw(f, &g, &cursor)) return false;
    while (!done(f) && !limit.expired) {
        loop_turn(w->loop);
        if (!draw(f, &g, &cursor)) break;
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
static bool is_failed(Fixture *f) {
    return state(f) == LSP_FAILED;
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
static bool reported(Fixture *f) {
    return strstr(f->ed.message, "reported") != NULL;
}
static bool no_server_slot_used(Fixture *f) {
    isize i;
    for (i = 0; i < LANGUAGE_SERVERS_MAX; i++) {
        if (f->ed.language_servers.items[i].language) return false;
    }
    return true;
}
static bool both_buffers_have_diagnostics(Fixture *f) {
    return f->ed.buffer_count == 2 && f->ed.buffers[0]->doc.diagnostics.count == 2 &&
           f->ed.buffers[1]->doc.diagnostics.count == 2;
}
static bool popup_up(Fixture *f) {
    return f->ed.popup.shown;
}

// True if `p` is up holding `want`.
static bool popup_holds(Fixture *f, const Popup *p, const char *want) {
    Str flat = {0};
    bool ok;
    arena_reset(&f->check);
    ok = p->shown && rope_to_str(&f->check, p->text, &flat) == CX_OK &&
         str_eq(flat, str_from_cstr(want));
    if (!ok) fprintf(stderr, "  popup is \"%.*s\"\n", (int)flat.len, (const char *)flat.ptr);
    return ok;
}
static bool popup_is(Fixture *f, const char *want) {
    return popup_holds(f, &f->ed.popup, want);
}
static bool signature_is(Fixture *f, const char *want) {
    return popup_holds(f, &f->ed.signature, want);
}

static const LspClient *client_of(const Fixture *f) {
    const LanguageServer *s = f->ed.buffer->server.server;
    return s ? &s->client : NULL;
}
static bool has_settings_answer(Fixture *f) {
    isize i, kept = f->ed.messages_said < EDITOR_MESSAGES_KEPT ? f->ed.messages_said
                                                                : EDITOR_MESSAGES_KEPT;
    for (i = 0; i < kept; i++) {
        if (strstr(f->ed.messages[i].text, "'result':[1,null,[1,true],{'alpha':{'beta':1,'name':'x'}")) {
            return true;
        }
    }
    return false;
}
static bool is_indexing_and_logged(Fixture *f) {
    const LspClient *c = client_of(f);
    const LspProgress *p = c ? lsp_client_progress(c) : NULL;
    return p && p->percentage == 42 && c->log.len >= 30;
}
static bool is_not_indexing(Fixture *f) {
    const LspClient *c = client_of(f);
    return c && lsp_client_progress(c) == NULL;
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
    // The server's code for each follows its words, a number as its digits.
    CHECK(str_eq(d->items[1].message, S("opened as stand [W1]")));
    CHECK(str_eq(d->items[0].message, S("caf\xC3\xA9 \"q\" [7]")));
    CHECK(d->items[0].tags == 0 &&
          d->items[1].tags == (DIAGNOSTIC_TAG_UNNECESSARY | DIAGNOSTIC_TAG_DEPRECATED));
    // Counted in the status line, marked in the gutter, underlined, and
    // with the cursor on one, said in the message line.
    CHECK(row_has(&g, 8, "E1 W1"));
    CHECK(style_eq(grid_cell_const(&g, 0, 0)->style, f.ed.theme.diagnostic[DIAGNOSTIC_ERROR]));
    CHECK(style_eq(grid_cell_const(&g, 0, 1)->style, f.ed.theme.diagnostic[DIAGNOSTIC_WARNING]));
    CHECK(str_eq(grid_cell_text(&g, grid_cell_const(&g, 0, 2)), S(" "))); // nothing said of line 3
    CHECK((grid_cell_const(&g, 5 + 3, 1)->style.attrs & ATTR_UNDERLINE) != 0); // "b" of "int b"
    CHECK((grid_cell_const(&g, 5 + 1, 1)->style.attrs & ATTR_UNDERLINE) == 0);
    // Unused and deprecated, as the server tagged it: dim, and struck through.
    CHECK((grid_cell_const(&g, 5 + 3, 1)->style.attrs & (ATTR_DIM | ATTR_STRIKE)) ==
          (ATTR_DIM | ATTR_STRIKE));
    CHECK((grid_cell_const(&g, 5 + 1, 1)->style.attrs & (ATTR_DIM | ATTR_STRIKE)) == 0);
    f.ed.message[0] = 0; // (the hint that a grammar can be had)
    CHECK(draw(&f, &g, &cursor) && row_has(&g, 9, "caf\xC3\xA9 \"q\" [7]"));
    // All of them, to choose from.
    press(&f, "space d");
    CHECK(f.ed.mode == MODE_PICKER && f.ed.picker.count == 2);
    CHECK(str_eq(f.ed.picker.items[1].text, S("2:3 warning opened as stand [W1]")));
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
    command(&f, "format");
    CHECK(message_text(&f, "cannot format"));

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

    // The picker keeps where each diagnostic starts: a list that replaces
    // the one it was made from while it is open does not send it elsewhere.
    {
        isize at = d->items[1].from;
        Diagnostic later[3] = {{.from = 0, .to = 1, .message = S_INIT("a")},
                               {.from = 1, .to = 2, .message = S_INIT("b")},
                               {.from = 0, .to = 0, .message = S_INIT("c")}};
        later[2].from = at;
        later[2].to = at + 1;
        press(&f, "space d");
        CHECK(f.ed.mode == MODE_PICKER && f.ed.picker.count == 2);
        CHECK(diagnostics_set(&f.ed.doc->diagnostics, later, 3, f.ed.doc->text.len) == CX_OK);
        press(&f, "down enter");
        CHECK(f.ed.mode == MODE_NORMAL &&
              range_from(selection_primary(&f.ed.doc->selection)) == at);
    }

    // A buffer closed is closed in the server too: no more is heard of it,
    // and with no file left the server is stopped and its place is free.
    command(&f, "bc!");
    CHECK(f.ed.buffer_count == 1 && f.ed.buffer->server.server == NULL);
    CHECK(draw(&f, &g, &cursor) && f.ed.doc->diagnostics.count == 0);
    CHECK(await(&f, &w, no_server_slot_used));

    close_probe(&f);
}

// A report may name its file with other spelling than the editor's.
static void test_language_servers_spelling(void) {
    static Fixture f;
    Waiting w = {0};
    char server[600];

    snprintf(server, sizeof server, "language-server = ['%s', 'respell']", TEST_LSP_SERVER_PATH);
    if (!open_probe(&f, &w, server)) return;
    f.ed.use_language_servers = true;
    CHECK(await(&f, &w, is_ready) && await(&f, &w, has_two_diagnostics));
    close_probe(&f);
}

// A report for a version older than the text the server was last told of is
// dropped, even when it comes after one for the version.
static void test_language_servers_stale(void) {
    static Fixture f;
    Waiting w = {0};
    char server[600];

    snprintf(server, sizeof server, "language-server = ['%s', 'stale']", TEST_LSP_SERVER_PATH);
    if (!open_probe(&f, &w, server)) return;
    f.ed.use_language_servers = true;
    CHECK(await(&f, &w, is_ready) && await(&f, &w, has_two_diagnostics));
    f.ed.message[0] = 0;
    press(&f, "i");
    type(&f, "X");
    press(&f, "esc");
    CHECK(await(&f, &w, reported));
    CHECK(f.ed.doc->diagnostics.count == 1 &&
          str_eq(f.ed.doc->diagnostics.items[0].message, S("fresh")));
    close_probe(&f);
}

// A file loaded and never shown is open in its server all the same.
static void test_language_servers_hidden(void) {
    static Fixture f;
    Waiting w = {0};
    char server[600];
    const char *const second[] = {"celix_lsp_probe2.stand="};

    snprintf(server, sizeof server, "language-server = ['%s', 'good']", TEST_LSP_SERVER_PATH);
    if (!open_probe(&f, &w, server)) return;
    CHECK(test_write_file(&f.check, S("celix_lsp_probe2.stand"), S("int a;\nint b;\n")));
    command(&f, "o celix_lsp_probe2.stand");
    CHECK(f.ed.buffer_count == 2);
    f.ed.use_language_servers = true;
    CHECK(await(&f, &w, both_buffers_have_diagnostics));
    CHECK(test_remove_tree(&f.check, second, ARRAY_COUNT(second)));
    close_probe(&f);
}

// More languages with a missing server than there are places for servers:
// the last is still told it is not installed, as a note, and not that there
// is no room.
static void test_language_servers_places(void) {
    static Fixture f;
    static char paths[LANGUAGE_SERVERS_MAX + 1][40];
    static char entries_text[LANGUAGE_SERVERS_MAX + 1][42];
    static const char *entries[LANGUAGE_SERVERS_MAX + 3];
    Waiting w = {0};
    Grid g;
    ViewCursor cursor = {0, 0, false};
    StrBuf toml;
    char line[64];
    Status st;
    isize i, n = LANGUAGE_SERVERS_MAX + 1;

    if (!fixture_start(&f)) return;
    editor_resize(&f.ed, 90, 10);
    st = dir_create(&f.check, S(RUNTIME));
    CHECK(st == CX_OK || st == CX_ERR_EXISTS);
    strbuf_init(&toml, &f.check);
    for (i = 0; i < n; i++) {
        CHECK(strbuf_appendf(&toml,
                             "[lang%02d]\nfile-types = [\"m%02d\"]\n"
                             "language-server = ['celix-no-such-server-%02d']\n",
                             (int)i + 1, (int)i + 1, (int)i + 1) == CX_OK);
    }
    CHECK(test_write_file(&f.check, S(RUNTIME "/languages.toml"), strbuf_str(&toml)));
    entries[0] = RUNTIME "/";
    entries[1] = RUNTIME "/languages.toml=";
    if (!fixture_attach_loop(&f, on_wake, &w)) return;
    w.loop = f.loop;
    CHECK(editor_add_runtime_dir(&f.ed, S(RUNTIME)) == CX_OK);
    for (i = 0; i < n; i++) {
        snprintf(paths[i], sizeof paths[i], "celix_lsp_many_%02d.m%02d", (int)i + 1, (int)i + 1);
        snprintf(entries_text[i], sizeof entries_text[i], "%s=", paths[i]);
        entries[i + 2] = entries_text[i];
        CHECK(test_write_file(&f.check, str_from_cstr(paths[i]), S("x\n")));
        snprintf(line, sizeof line, "o %s", paths[i]);
        command(&f, line);
    }
    CHECK(f.ed.buffer_count == n);
    f.ed.use_language_servers = true;
    f.ed.message[0] = 0;
    CHECK(draw(&f, &g, &cursor) && message_text(&f, "celix-no-such-server-17 is not installed"));
    CHECK(!f.ed.message_is_error && !strstr(f.ed.message, "No room"));
    CHECK(test_remove_tree(&f.check, entries, (usize)n + 2));
    fixture_end(&f);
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

    // What the thing under the cursor is: shown if the cursor has stayed,
    // dropped if it has moved.
    press(&f, "space k");
    command(&f, "w");
    CHECK(await(&f, &w, popup_up) && no_question_waits(&f));
    press(&f, "esc space k l");
    command(&f, "w");
    CHECK(await(&f, &w, no_question_waits) && !f.ed.popup.shown);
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

    // A popup is for the window that asked only, at its cursor.
    press(&f, "space k C-w v");
    command(&f, "w");
    CHECK(await(&f, &w, no_question_waits) && !f.ed.popup.shown);
    close_probe(&f);
}

// What the thing under the cursor is, in each form the protocol allows.
static void test_language_servers_hover(void) {
    static Fixture f;
    Waiting w = {0};
    Grid g;
    ViewCursor cursor = {0, 0, false};
    char server[600];

    snprintf(server, sizeof server, "language-server = ['%s', 'good']", TEST_LSP_SERVER_PATH);
    if (!open_probe(&f, &w, server)) return;
    f.ed.use_language_servers = true;
    CHECK(await(&f, &w, is_ready) && await(&f, &w, has_two_diagnostics));

    // Nothing to say: said so, and no popup.
    f.ed.message[0] = 0;
    press(&f, "space k");
    CHECK(await(&f, &w, has_message) && message_text(&f, "Nothing is said") && !f.ed.popup.shown);
    // Plain text, in a popup below the cursor.
    press(&f, "j space k");
    CHECK(await(&f, &w, popup_up) && popup_is(&f, "plain words"));
    CHECK(draw(&f, &g, &cursor) && row_has(&g, 3, "plain words"));
    // Markdown: as written, but for the lines of its code fences.
    press(&f, "j space k");
    CHECK(await(&f, &w, popup_up) &&
          popup_is(&f, "int c;\n\nThe **third** line, which is said of at such length that no "
                       "popup of eighty columns or fewer holds it in one row."));
    CHECK(draw(&f, &g, &cursor) && row_has(&g, 4, "int c;") && row_has(&g, 6, "The **third**"));
    close_probe(&f);

    // The older forms: a string, code in a language, and a list of both.
    snprintf(server, sizeof server, "language-server = ['%s', 'marked']", TEST_LSP_SERVER_PATH);
    if (!open_probe(&f, &w, server)) return;
    f.ed.use_language_servers = true;
    CHECK(await(&f, &w, is_ready) && await(&f, &w, has_two_diagnostics));
    press(&f, "space k");
    CHECK(await(&f, &w, popup_up) && popup_is(&f, "a `string`"));
    press(&f, "j space k");
    CHECK(await(&f, &w, popup_up) && popup_is(&f, "int b;"));
    press(&f, "j space k");
    CHECK(await(&f, &w, popup_up) && popup_is(&f, "first\n\nint c;"));
    close_probe(&f);
}

// True if the picker's item `at` holds `part`.
static bool item_has(Fixture *f, isize at, const char *part) {
    char text[256];
    Str item;
    if (at >= f->ed.picker.count) return false;
    item = f->ed.picker.items[at].text;
    if (item.len >= (isize)sizeof text) return false;
    memcpy(text, item.ptr, (usize)item.len);
    text[item.len] = 0;
    if (!strstr(text, part)) fprintf(stderr, "  item %d is \"%s\"\n", (int)at, text);
    return strstr(text, part) != NULL;
}

// The number of items the next wait is for the picker to hold, and what its
// first holds.
static isize wanted_items;
static const char *wanted_first;
static bool has_wanted_items(Fixture *f) {
    return f->ed.mode == MODE_PICKER && f->ed.picker.count == wanted_items &&
           item_has(f, 0, wanted_first);
}

// The picker's selected item leads to `line` (from 0) of the probe file.
static bool selected_is_at(Fixture *f, isize line) {
    PickerPlace place = {0};
    const PickerItem *item;
    if (picker_filter(&f->ed.picker) != CX_OK || !f->ed.picker.place) return false;
    item = picker_selected(&f->ed.picker);
    return item && f->ed.picker.place(&f->ed, item, &place) == CX_OK && place.line == line &&
           str_eq(path_base(place.path), S(PROBE));
}

// The symbols of a document, in each shape the protocol gives them: nested,
// and flat with the container named. Each is listed with its kind, name and
// line, previewed where it is, and gone to as a jump.
static void test_language_servers_document_symbols(void) {
    static Fixture f;
    Waiting w = {0};
    char server[600];
    const char *const manners[] = {"good", "flat"};
    isize m;

    for (m = 0; m < 2; m++) {
        snprintf(server, sizeof server, "language-server = ['%s', '%s']", TEST_LSP_SERVER_PATH,
                 manners[m]);
        if (!open_probe(&f, &w, server)) return;
        f.ed.use_language_servers = true;
        CHECK(await(&f, &w, is_ready) && await(&f, &w, has_two_diagnostics));

        press(&f, "space s");
        CHECK(await(&f, &w, in_picker) && f.ed.picker.count == 3);
        CHECK(item_has(&f, 0, "Class") && item_has(&f, 0, "Outer:2"));
        CHECK(item_has(&f, 1, "Method") && item_has(&f, 1, "inner (Outer):4"));
        CHECK(item_has(&f, 2, "Function") && item_has(&f, 2, "top:7"));
        type(&f, "top");
        CHECK(selected_is_at(&f, 6));
        press(&f, "enter");
        CHECK(f.ed.mode == MODE_NORMAL && rope_byte_to_line(f.ed.doc->text,
                  range_from(selection_primary(&f.ed.doc->selection))) == 6);
        press(&f, "C-o");
        CHECK(rope_byte_to_line(f.ed.doc->text, range_from(selection_primary(&f.ed.doc->selection))) == 0);
        close_probe(&f);
    }
}

// The symbols of the project are asked for again as the query changes; the
// question before is called off, and what comes of it never shown.
static void test_language_servers_workspace_symbols(void) {
    static Fixture f;
    Waiting w = {0};
    char server[600];

    snprintf(server, sizeof server, "language-server = ['%s', 'good']", TEST_LSP_SERVER_PATH);
    if (!open_probe(&f, &w, server)) return;
    f.ed.use_language_servers = true;
    CHECK(await(&f, &w, is_ready) && await(&f, &w, has_two_diagnostics));

    press(&f, "space S");
    wanted_items = 2;
    wanted_first = "alpha";
    CHECK(await(&f, &w, has_wanted_items));
    CHECK(item_has(&f, 0, "Function") && item_has(&f, 0, PROBE ":2"));
    CHECK(item_has(&f, 1, "Struct") && item_has(&f, 1, "omega (lib)") && item_has(&f, 1, PROBE ":1"));
    type(&f, "x");
    wanted_items = 1;
    wanted_first = "hit_x";
    CHECK(await(&f, &w, has_wanted_items) && item_has(&f, 0, "Variable"));
    type(&f, "y");
    wanted_first = "hit_xy";
    CHECK(await(&f, &w, has_wanted_items));
    CHECK(selected_is_at(&f, 6));
    press(&f, "enter");
    CHECK(f.ed.mode == MODE_NORMAL && rope_byte_to_line(f.ed.doc->text,
              range_from(selection_primary(&f.ed.doc->selection))) == 6);
    CHECK(await(&f, &w, no_question_waits));
    close_probe(&f);

    // Held back by the server: typing calls off the question, which it is
    // told of, and closing the picker calls off the last.
    snprintf(server, sizeof server, "language-server = ['%s', 'slow']", TEST_LSP_SERVER_PATH);
    if (!open_probe(&f, &w, server)) return;
    f.ed.use_language_servers = true;
    CHECK(await(&f, &w, is_ready) && await(&f, &w, has_two_diagnostics));
    press(&f, "space S");
    CHECK(await(&f, &w, one_question_waits));
    f.ed.message[0] = 0;
    type(&f, "a");
    CHECK(await(&f, &w, has_message) && message_text(&f, "cancelled") && questions_waiting(&f) == 1);
    CHECK(f.ed.picker.count == 0);
    f.ed.message[0] = 0;
    press(&f, "esc");
    CHECK(await(&f, &w, no_question_waits) && await(&f, &w, has_message));
    CHECK(message_text(&f, "cancelled") && f.ed.mode == MODE_NORMAL);
    close_probe(&f);
}

static bool menu_up(Fixture *f) {
    return f->ed.menu.shown;
}
static bool no_typing_question(Fixture *f) {
    isize i;
    for (i = 0; i < LANGUAGE_SERVERS_TYPING_MAX; i++) {
        if (f->ed.language_servers.typing[i].question.ed) return false;
    }
    return true;
}
static bool asking_completions(const Fixture *f) {
    isize i;
    for (i = 0; i < LANGUAGE_SERVERS_TYPING_MAX; i++) {
        const TypingQuestion *t = &f->ed.language_servers.typing[i];
        if (t->question.ed && !t->resolving) return true;
    }
    return false;
}
static bool menu_down_and_settled(Fixture *f) {
    return !f->ed.menu.shown && no_typing_question(f);
}
// The popup the next wait is for.
static const char *wanted_popup;
static bool popup_is_wanted(Fixture *f) {
    return popup_is(f, wanted_popup);
}

// Moves the menu's selection to the item labelled `label`.
static bool choose(Fixture *f, const char *label) {
    int i;
    for (i = 0; i < MENU_ROWS_MAX && f->ed.menu.shown; i++) {
        const MenuItem *item = menu_selected_item(&f->ed.menu);
        if (item && str_eq(item->label, str_from_cstr(label))) return true;
        press(f, "C-n");
    }
    fprintf(stderr, "  no item \"%s\" in the menu\n", label);
    return false;
}

// Completions in insert mode: asked for by C-x and by typing, put in as the
// server says, as one undo step with the typing, and said more of when
// selected.
static void test_language_servers_completion(void) {
    static Fixture f;
    Waiting w = {0};
    Grid g;
    ViewCursor cursor = {0, 0, false};
    char server[600];

    snprintf(server, sizeof server, "language-server = ['%s', 'complete']", TEST_LSP_SERVER_PATH);
    if (!open_probe(&f, &w, server)) return;
    f.ed.use_language_servers = true;
    CHECK(await(&f, &w, is_ready) && await(&f, &w, has_two_diagnostics));

    // Not asked of one character typed; asked by C-x, and narrowed by what
    // is typed on. Accepting puts in the insertText, in the typing's undo step.
    press(&f, "3 j o");
    type(&f, "a");
    CHECK(!asking_completions(&f) && !f.ed.menu.shown);
    press(&f, "C-x");
    CHECK(await(&f, &w, menu_up) && f.ed.menu.match_count == 4);
    type(&f, "l");
    CHECK(f.ed.menu.shown && f.ed.menu.match_count == 2 && !asking_completions(&f));
    CHECK(choose(&f, "alphabet"));
    press(&f, "enter");
    CHECK(!f.ed.menu.shown && f.ed.mode == MODE_INSERT);
    type(&f, "!");
    CHECK(text_is(&f, "int a;\nint b;\nint c;\n4\nalphabet_soup!\n5\n6\n7 seven\n8\n"));
    press(&f, "esc u");
    CHECK(text_is(&f, "int a;\nint b;\nint c;\n4\n5\n6\n7 seven\n8\n"));

    // Asked by typing two characters of a word. A TextEdit replaces what
    // the server says, which grows by what was typed after it was asked;
    // the edit elsewhere that goes with it is made too.
    press(&f, "o");
    type(&f, "ga");
    CHECK(await(&f, &w, menu_up));
    type(&f, "m");
    CHECK(choose(&f, "gamma"));
    press(&f, "enter");
    type(&f, "!");
    CHECK(text_is(&f,
                  "#include <gamma>\nint a;\nint b;\nint c;\n4\ngamma_ray!\n5\n6\n7 seven\n8\n"));
    press(&f, "esc u");
    CHECK(text_is(&f, "int a;\nint b;\nint c;\n4\n5\n6\n7 seven\n8\n"));

    // Of an edit that may insert or replace, inserting: what follows the
    // cursor stays.
    press(&f, "o");
    type(&f, "XYZ");
    press(&f, "left left left");
    type(&f, "de");
    CHECK(await(&f, &w, menu_up) && choose(&f, "delta"));
    press(&f, "enter");
    CHECK(text_is(&f, "int a;\nint b;\nint c;\n4\ndeltaXYZ\n5\n6\n7 seven\n8\n"));
    press(&f, "esc u");

    // An answer to a word no longer being typed is dropped.
    press(&f, "o");
    type(&f, "al ");
    CHECK(await(&f, &w, no_typing_question) && !f.ed.menu.shown);
    press(&f, "esc u");

    // Asked by the server's own character, from where it was typed. Its
    // list is incomplete, so typing on asks again, and that answer has
    // nothing for what has been typed.
    press(&f, "o");
    type(&f, "x.");
    CHECK(await(&f, &w, menu_up));
    CHECK(f.ed.menu.from == selection_primary(&f.ed.doc->selection).head);
    CHECK(str_starts_with(menu_selected_item(&f.ed.menu)->label, S("member")));
    type(&f, "me");
    CHECK(await(&f, &w, menu_down_and_settled));
    press(&f, "esc u");

    // Asked by a trigger of two characters once both are typed.
    press(&f, "o");
    type(&f, "x-");
    CHECK(!asking_completions(&f));
    type(&f, ">");
    CHECK(await(&f, &w, menu_up));
    CHECK(str_starts_with(menu_selected_item(&f.ed.menu)->label, S("member")));
    press(&f, "esc u");

    // A snippet: its first placeholder selected, for what is typed to
    // replace; tab goes on to the next stop.
    press(&f, "o");
    type(&f, "sn");
    CHECK(await(&f, &w, menu_up) && choose(&f, "snip"));
    press(&f, "enter");
    CHECK(f.ed.snippet.active && sel_is(&f, "28-33"));
    type(&f, "x");
    press(&f, "tab");
    type(&f, "y");
    CHECK(text_is(&f, "int a;\nint b;\nint c;\n4\nsnip(x,\ny)\n5\n6\n7 seven\n8\n"));
    press(&f, "esc u");
    // In a document whose lines end in CRLF, the stops are where they are in
    // the text put in, its line breaks made CRLF.
    press(&f, "o");
    type(&f, "sn");
    f.ed.doc->line_ending = TEXT_LINE_ENDING_CRLF;
    CHECK(await(&f, &w, menu_up) && choose(&f, "snip"));
    press(&f, "enter");
    CHECK(sel_is(&f, "28-33"));
    press(&f, "tab");
    CHECK(sel_is(&f, "36-36"));
    press(&f, "esc u");
    f.ed.doc->line_ending = TEXT_LINE_ENDING_LF;

    // What is said of the item selected, beside the menu: at once what came
    // with it, then what the server says when asked for more.
    press(&f, "o");
    type(&f, "do");
    CHECK(await(&f, &w, menu_up) && choose(&f, "docs"));
    wanted_popup = "int docs\n\nresolved docs";
    CHECK(await(&f, &w, popup_is_wanted));
    CHECK(draw(&f, &g, &cursor) && row_has(&g, f.ed.menu.y, " docs ┌") &&
          row_has(&g, f.ed.menu.y + 1, "│ int docs"));
    press(&f, "esc");
    CHECK(!f.ed.menu.shown && !f.ed.popup.shown);
    press(&f, "u");

    // At every cursor the same stretch around it is replaced by the same
    // text, the server's edit elsewhere is made once, and it is all one undo
    // step with the typing.
    press(&f, "o");
    type(&f, "ga\nga");
    CHECK(await(&f, &w, menu_up) && await(&f, &w, no_typing_question));
    {
        Range points[2] = {range_point(25), range_point(28)};
        Selection two;
        CHECK(selection_from_ranges(&f.check, points, 2, 1, &two) == CX_OK);
        CHECK(document_set_selection(f.ed.doc, &two) == CX_OK);
    }
    CHECK(choose(&f, "gamma"));
    press(&f, "enter");
    CHECK(text_is(&f, "#include <gamma>\nint a;\nint b;\nint c;\n4\ngamma_ray\ngamma_ray\n5\n6\n7 "
                      "seven\n8\n"));
    CHECK(sel_is(&f, "49-49 59-59*"));
    press(&f, "esc u");
    CHECK(text_is(&f, "int a;\nint b;\nint c;\n4\n5\n6\n7 seven\n8\n"));
    close_probe(&f);
}

static bool is_formatted(Fixture *f) {
    return rope_byte_at(f->ed.doc->text, 0) == 'l';
}

// :format applies the server's edits when it answers, as one undo step,
// unless the text has changed by then. The stand-in keeps each answer back
// until it is next told something.
static void test_language_servers_format(void) {
    static Fixture f;
    Waiting w = {0};
    char server[600];

    snprintf(server, sizeof server, "language-server = ['%s', 'format']", TEST_LSP_SERVER_PATH);
    if (!open_probe(&f, &w, server)) return;
    f.ed.use_language_servers = true;
    CHECK(await(&f, &w, is_ready) && await(&f, &w, has_two_diagnostics));

    // Typed on before the answer comes: it is about text that is no more.
    command(&f, "format");
    CHECK(questions_waiting(&f) == 1);
    press(&f, "i");
    type(&f, "X");
    press(&f, "esc");
    CHECK(await(&f, &w, has_changed_diagnostic) && questions_waiting(&f) == 0);
    CHECK(text_is(&f, "Xint a;\nint b;\nint c;\n4\n5\n6\n7 seven\n8\n"));

    // Saving brings the answer, and the text is still the one asked about.
    press(&f, "u");
    command(&f, "format");
    command(&f, "w");
    CHECK(await(&f, &w, is_formatted));
    CHECK(text_is(&f, "long a;\nlong b;\nint c;\n// 4 tabs\n4\n5\n6\n7 SEVEN\n8\n"));
    press(&f, "u");
    CHECK(text_is(&f, "int a;\nint b;\nint c;\n4\n5\n6\n7 seven\n8\n"));
    close_probe(&f);
}

static bool three_selected(Fixture *f) {
    return f->ed.doc->selection.len == 3;
}

// Where the thing under the cursor is named becomes the selections, the one
// the cursor was in primary; nowhere, and they stay as they were. An answer
// that comes after the text has changed is dropped.
static void test_language_servers_highlight(void) {
    static Fixture f;
    Waiting w = {0};
    char server[600];

    snprintf(server, sizeof server, "language-server = ['%s', 'good']", TEST_LSP_SERVER_PATH);
    if (!open_probe(&f, &w, server)) return;
    f.ed.use_language_servers = true;
    CHECK(await(&f, &w, is_ready) && await(&f, &w, has_two_diagnostics));
    cursor_at(&f, 11);
    press(&f, "space h");
    CHECK(await(&f, &w, three_selected) && sel_is(&f, "4-5 11-12* 18-19"));
    cursor_at(&f, 2);
    f.ed.message[0] = 0;
    press(&f, "space h");
    CHECK(await(&f, &w, has_message) && message_text(&f, "Nothing under the cursor is named"));
    CHECK(sel_is(&f, "2-3"));
    close_probe(&f);

    snprintf(server, sizeof server, "language-server = ['%s', 'slow']", TEST_LSP_SERVER_PATH);
    if (!open_probe(&f, &w, server)) return;
    f.ed.use_language_servers = true;
    CHECK(await(&f, &w, is_ready) && await(&f, &w, has_two_diagnostics));
    cursor_at(&f, 11);
    press(&f, "space h");
    CHECK(questions_waiting(&f) == 1);
    press(&f, "i");
    type(&f, "X");
    press(&f, "esc");
    CHECK(await(&f, &w, has_changed_diagnostic) && questions_waiting(&f) == 0);
    CHECK(f.ed.doc->selection.len == 1);
    close_probe(&f);

    snprintf(server, sizeof server, "language-server = ['%s', 'utf16']", TEST_LSP_SERVER_PATH);
    if (!open_probe(&f, &w, server)) return;
    f.ed.use_language_servers = true;
    CHECK(await(&f, &w, is_ready) && await(&f, &w, has_two_diagnostics));
    press(&f, "space h");
    CHECK(message_text(&f, "cannot say where things are named"));
    close_probe(&f);
}

// `=` asks the server to format each selection and makes the edits of all the
// answers together, as one undo step, or none of them.
static void test_language_servers_format_selections(void) {
    static Fixture f;
    Waiting w = {0};
    const char *const original = "int a;\nint b;\nint c;\n4\n5\n6\n7 seven\n8\n";
    char server[600];
    Range two[2] = {{4, 5, -1}, {18, 19, -1}};
    Range overlapping[2] = {{27, 28, -1}, {35, 36, -1}};

    // A server that formats whole documents only.
    snprintf(server, sizeof server, "language-server = ['%s', 'good']", TEST_LSP_SERVER_PATH);
    if (!open_probe(&f, &w, server)) return;
    f.ed.use_language_servers = true;
    CHECK(await(&f, &w, is_ready) && await(&f, &w, has_two_diagnostics));
    press(&f, "=");
    CHECK(message_text(&f, "cannot format a selection"));
    close_probe(&f);

    snprintf(server, sizeof server, "language-server = ['%s', 'formatfast']",
             TEST_LSP_SERVER_PATH);
    if (!open_probe(&f, &w, server)) return;
    f.ed.use_language_servers = true;
    CHECK(await(&f, &w, is_ready) && await(&f, &w, has_two_diagnostics));
    CHECK(editor_select(&f.ed, two, 2, 0) == CX_OK);
    press(&f, "=");
    CHECK(questions_waiting(&f) == 2);
    CHECK(await(&f, &w, no_question_waits));
    CHECK(text_is(&f, "int [0:4-0:5];\nint b;\nint [2:4-2:5];\n4\n5\n6\n7 seven\n8\n"));
    press(&f, "u");
    CHECK(text_is(&f, original));
    // The answer for the first selection reaches into the second's.
    CHECK(editor_select(&f.ed, overlapping, 2, 0) == CX_OK);
    press(&f, "=");
    CHECK(await(&f, &w, no_question_waits) && text_is(&f, original));
    CHECK(message_text(&f, "Cannot format: the language server's edits overlap"));
    close_probe(&f);

    // One answer refused: nothing is made.
    snprintf(server, sizeof server, "language-server = ['%s', 'formatfail']",
             TEST_LSP_SERVER_PATH);
    if (!open_probe(&f, &w, server)) return;
    f.ed.use_language_servers = true;
    CHECK(await(&f, &w, is_ready) && await(&f, &w, has_two_diagnostics));
    CHECK(editor_select(&f.ed, two, 2, 0) == CX_OK);
    press(&f, "=");
    CHECK(await(&f, &w, no_question_waits) && text_is(&f, original));
    CHECK(message_text(&f, "Cannot format: syntax error"));
    close_probe(&f);

    // Typed on before the answer comes: it is about text that is no more.
    snprintf(server, sizeof server, "language-server = ['%s', 'format']", TEST_LSP_SERVER_PATH);
    if (!open_probe(&f, &w, server)) return;
    f.ed.use_language_servers = true;
    CHECK(await(&f, &w, is_ready) && await(&f, &w, has_two_diagnostics));
    press(&f, "=");
    CHECK(questions_waiting(&f) == 1);
    press(&f, "i");
    type(&f, "X");
    press(&f, "esc");
    CHECK(await(&f, &w, has_changed_diagnostic) && questions_waiting(&f) == 0);
    CHECK(text_is(&f, "Xint a;\nint b;\nint c;\n4\n5\n6\n7 seven\n8\n"));
    close_probe(&f);
}

// `space D`: the diagnostics of every open document; choosing one shows its
// buffer, and going back returns to where the cursor was.
static void test_language_servers_workspace_diagnostics(void) {
    static Fixture f;
    Waiting w = {0};
    char server[600];
    const char *const second[] = {"celix_lsp_probe2.stand="};

    snprintf(server, sizeof server, "language-server = ['%s', 'good']", TEST_LSP_SERVER_PATH);
    if (!open_probe(&f, &w, server)) return;
    CHECK(test_write_file(&f.check, S("celix_lsp_probe2.stand"), S("int a;\nint b;\n")));
    command(&f, "o celix_lsp_probe2.stand");
    f.ed.use_language_servers = true;
    CHECK(await(&f, &w, both_buffers_have_diagnostics));
    press(&f, "space D");
    CHECK(f.ed.mode == MODE_PICKER && f.ed.picker.count == 4);
    CHECK(str_eq(f.ed.picker.items[1].text, S(PROBE ":2:3 warning opened as stand [W1]")));
    CHECK(str_eq(f.ed.picker.items[2].text,
                 S("celix_lsp_probe2.stand:1:1 error caf\xC3\xA9 \"q\" [7]")));
    press(&f, "down enter");
    CHECK(f.ed.mode == MODE_NORMAL && f.ed.buffer == f.ed.buffers[0] && sel_is(&f, "9-12"));
    press(&f, "C-o");
    CHECK(f.ed.buffer == f.ed.buffers[1]);
    CHECK(test_remove_tree(&f.check, second, ARRAY_COUNT(second)));
    close_probe(&f);
}

static bool in_prompt(Fixture *f) {
    return f->ed.mode == MODE_PROMPT;
}
static bool prompt_holds(Fixture *f, const char *want) {
    return in_prompt(f) && str_eq(line_edit_text(&f->ed.prompt), str_from_cstr(want));
}
static bool is_saved(Fixture *f) {
    return !document_is_modified(f->ed.doc);
}
static bool none_modified(Fixture *f) {
    return editor_modified_count(&f->ed) == 0;
}
static bool save_is_over(Fixture *f) {
    return !f->ed.language_servers.save_waiting;
}

// True if `part` is in a message said lately: a server's own messages
// may have replaced the line since.
static bool said(const Fixture *f, const char *part) {
    isize i, kept = f->ed.messages_said < EDITOR_MESSAGES_KEPT ? f->ed.messages_said
                                                                : EDITOR_MESSAGES_KEPT;
    for (i = 0; i < kept; i++) {
        if (strstr(f->ed.messages[i].text, part)) return true;
    }
    return false;
}
static bool edits_answered(Fixture *f) {
    return said(f, "'id':951");
}

// Renames the thing at `at` to `name`, through the prompt, which must hold
// `offered` first; then waits for what is said of it.
static void rename_at(Fixture *f, Waiting *w, isize at, const char *offered, const char *name) {
    cursor_at(f, at);
    press(f, "space r");
    CHECK(await(f, w, in_prompt) && prompt_holds(f, offered));
    while (line_edit_text(&f->ed.prompt).len > 0) press(f, "backspace");
    type(f, name);
    f->ed.message[0] = 0;
    press(f, "enter");
    CHECK(await(f, w, has_message));
}

// A rename makes the server's edits across files, all or none; the server's
// own edits are made the same way.
static void test_language_servers_rename(void) {
    static Fixture f;
    Waiting w = {0};
    Buffer *other;
    char server[600];
    const char *const files[] = {"celix_lsp_other.stand="};
    const char *const original = "int a;\nint b;\nint c;\n4\n5\n6\n7 seven\n8\n";

    snprintf(server, sizeof server, "language-server = ['%s', 'rename']", TEST_LSP_SERVER_PATH);
    if (!open_probe(&f, &w, server)) return;
    CHECK(test_write_file(&f.check, S("celix_lsp_other.stand"), S("a = 1;\nb = a;\n")));
    f.ed.use_language_servers = true;
    CHECK(await(&f, &w, is_ready) && await(&f, &w, has_two_diagnostics));

    // Edits to a file that is not open overlap: nothing is changed, and the
    // file read for them is closed again.
    rename_at(&f, &w, 11, "old", "x");
    CHECK(message_text(&f, "nothing changed: its edits to celix_lsp_other.stand overlap"));
    CHECK(f.ed.buffer_count == 1 && text_is(&f, original));
    // A file to be created, and edits for a version older than the text.
    rename_at(&f, &w, 18, "old", "x");
    CHECK(message_text(&f, "it would create a file, which celix does not do"));
    rename_at(&f, &w, 21, "old", "x");
    CHECK(message_text(&f, "an edit is for an older text of " PROBE) && text_is(&f, original));
    // Nothing there to rename.
    cursor_at(&f, 23);
    f.ed.message[0] = 0;
    press(&f, "space r");
    CHECK(await(&f, &w, has_message) && message_text(&f, "Nothing to rename here"));

    // Offered the word under the cursor, then made in both files: the one not
    // open is read for it, and left unsaved. One undo step here.
    rename_at(&f, &w, 4, "a", "renamed");
    CHECK(message_text(&f, "Rename: 4 edits in 2 files (1 opened for it, not saved)"));
    CHECK(text_is(&f, "int renamed;\nint renamed;\nint c;\n4\n5\n6\n7 seven\n8\n"));
    other = f.ed.buffer_count == 2 ? f.ed.buffers[1] : NULL;
    CHECK(other && document_is_modified(&other->doc) && f.ed.buffer != other);
    arena_reset(&f.check);
    {
        Str flat = {0};
        CHECK(other && rope_to_str(&f.check, other->doc.text, &flat) == CX_OK &&
              str_eq(flat, S("renamed = 1;\nb = renamed;\n")));
    }
    press(&f, "u");
    CHECK(text_is(&f, original));

    // Saved: the server asks for a line before the first, which is made, and
    // for a file to be deleted, which is refused.
    command(&f, "w");
    CHECK(await(&f, &w, edits_answered));
    CHECK(said(&f, "'id':950,'result':{'applied':true}"));
    CHECK(said(&f, "'id':951,'result':{'applied':false,'failureReason':'it would delete a file"));
    CHECK(text_is(&f, "// saved\nint a;\nint b;\nint c;\n4\n5\n6\n7 seven\n8\n"));
    CHECK(test_remove_tree(&f.check, files, ARRAY_COUNT(files)));
    close_probe(&f);
}

// An answer to "may this be renamed" that is only a range offers the text of
// that range; a rename the server never answers ends in a message, with the
// text as it was.
static void test_language_servers_rename_edges(void) {
    static Fixture f;
    Waiting w = {0};
    char server[600];
    const char *const original = "int a;\nint b;\nint c;\n4\n5\n6\n7 seven\n8\n";

    snprintf(server, sizeof server, "language-server = ['%s', 'rename']", TEST_LSP_SERVER_PATH);
    if (!open_probe(&f, &w, server)) return;
    command(&f, "set language-server-timeout 1");
    f.ed.use_language_servers = true;
    CHECK(await(&f, &w, is_ready));
    cursor_at(&f, 27);
    press(&f, "space r");
    CHECK(await(&f, &w, in_prompt) && prompt_holds(&f, "seven"));
    press(&f, "esc");
    rename_at(&f, &w, 27, "seven", "hang");
    CHECK(message_text(&f, "Rename: nothing changed: timed out") && text_is(&f, original));
    CHECK(lsp_client_pending(client_of(&f)) == 0);
    close_probe(&f);
}


static bool starts_with_long(Fixture *f) {
    return rope_byte_at(f->ed.doc->text, 0) == 'l';
}
static bool starts_with_comment(Fixture *f) {
    return rope_byte_at(f->ed.doc->text, 0) == '/';
}
static bool second_line_long(Fixture *f) {
    return rope_byte_at(f->ed.doc->text, 7) == 'l';
}

// Code actions for the selection, offered in the menu at the cursor: one
// with edits, one whose command has the server ask for edits, one that is
// asked about again for its edits. The diagnostics the selection overlaps
// go with the question as the server sent them.
static void test_language_servers_code_actions(void) {
    static Fixture f;
    Waiting w = {0};
    Grid g;
    ViewCursor cursor = {0, 0, false};
    char server[600];
    const char *const original = "int a;\nint b;\nint c;\n4\n5\n6\n7 seven\n8\n";

    snprintf(server, sizeof server, "language-server = ['%s', 'actions']", TEST_LSP_SERVER_PATH);
    if (!open_probe(&f, &w, server)) return;
    f.ed.use_language_servers = true;
    CHECK(await(&f, &w, is_ready) && await(&f, &w, has_two_diagnostics));

    // The first two lines: both diagnostics are sent, each with its own
    // message, its code as it came and its data. The disabled action and the
    // one with no title are not offered.
    press(&f, "x x space a");
    CHECK(await(&f, &w, menu_up) && f.ed.menu.match_count == 3);
    CHECK(said(&f, "{'severity':2,'code':'W1','source':'stand-in','message':'opened as "));
    CHECK(said(&f, "'tags':[1,2],'data':{'fix':[1,'x']}}"));
    CHECK(said(&f, "{'severity':1,'code':7,'message':'caf"));
    CHECK(draw(&f, &g, &cursor) && row_has(&g, f.ed.menu.y, "Make it long") &&
          row_has(&g, f.ed.menu.y + 2, "Resolve me"));
    // Any other key puts it away, and does what it does.
    press(&f, "esc");
    CHECK(!f.ed.menu.shown && f.ed.mode == MODE_NORMAL);

    // Its edits are made.
    press(&f, "g g space a");
    CHECK(await(&f, &w, menu_up) && choose(&f, "Make it long"));
    press(&f, "enter");
    CHECK(await(&f, &w, starts_with_long));
    CHECK(text_is(&f, "long a;\nint b;\nint c;\n4\n5\n6\n7 seven\n8\n"));
    press(&f, "u");

    // Its command is run, and the server's edits made.
    press(&f, "g g space a");
    CHECK(await(&f, &w, menu_up) && choose(&f, "Run a command"));
    press(&f, "enter");
    CHECK(await(&f, &w, starts_with_comment));
    CHECK(text_is(&f, "// ran\nint a;\nint b;\nint c;\n4\n5\n6\n7 seven\n8\n"));
    press(&f, "u");

    // Neither: asked about again, and the edits it then has are made.
    press(&f, "g g space a");
    CHECK(await(&f, &w, menu_up) && choose(&f, "Resolve me"));
    press(&f, "enter");
    CHECK(await(&f, &w, second_line_long));
    CHECK(text_is(&f, "int a;\nlong b;\nint c;\n4\n5\n6\n7 seven\n8\n"));
    press(&f, "u");
    CHECK(text_is(&f, original));

    // None.
    cursor_at(&f, 21);
    f.ed.message[0] = 0;
    press(&f, "space a");
    CHECK(await(&f, &w, has_message) && message_text(&f, "No code actions"));

    // An answer to text that has changed since is dropped.
    cursor_at(&f, 23);
    press(&f, "space a");
    CHECK(questions_waiting(&f) == 1);
    press(&f, "i");
    type(&f, "X");
    press(&f, "esc");
    CHECK(await(&f, &w, no_question_waits) && !f.ed.menu.shown);
    close_probe(&f);
}

// What the probe file holds, and what the stand-in's formatting makes of its
// first lines (it does the same to any text, so each document is formatted
// once), then what `change_document` adds after them.
#define PLAIN "int a;\nint b;\nint c;\n4\n5\n6\n7 seven\n8\n"
#define FORMATTED "long a;\nlong b;\nint c;\n// 4 tabs\n4\n5\n6\n7 SEVEN\n8\n"
#define SECOND "celix_lsp_probe2.stand"

// A line more at the end of the document, which the formatting leaves be.
static void change_document(Fixture *f, const char *line) {
    press(f, "g e o");
    type(f, line);
    press(f, "esc");
}

// Opens the probe file in a ready editor whose server is the stand-in in
// `manner`, and which has `lines` more in its languages.toml.
static bool open_formatting(Fixture *f, Waiting *w, const char *manner, const char *lines) {
    char server[700];
    snprintf(server, sizeof server, "language-server = ['%s', '%s']\n%s", TEST_LSP_SERVER_PATH,
             manner, lines);
    if (!open_probe(f, w, server)) return false;
    f->ed.use_language_servers = true;
    return await(f, w, is_ready) && await(f, w, has_two_diagnostics);
}

// With `format-on-save`, a save asks the server first and the editor goes on
// meanwhile; the answer's edits are applied, and then the file is written.
static void test_language_servers_format_on_save(void) {
    static Fixture f;
    Waiting w = {0};
    const char *const second[] = {SECOND "="};

    if (!open_formatting(&f, &w, "formatfast", "")) return;
    // Off, as it is to begin with: saved at once.
    change_document(&f, "one");
    command(&f, "w");
    CHECK(is_saved(&f) && questions_waiting(&f) == 0 && !f.ed.language_servers.save_waiting);
    CHECK(test_file_is(&f.check, S(PROBE), S(PLAIN "\none")));

    // On: not saved yet, and keys pressed meanwhile are not lost.
    command(&f, "set format-on-save true");
    change_document(&f, "two");
    command(&f, "w");
    CHECK(f.ed.language_servers.save_waiting && !is_saved(&f) && questions_waiting(&f) == 1);
    press(&f, "g g");
    CHECK(await(&f, &w, is_saved) && !f.ed.language_servers.save_waiting);
    CHECK(rope_byte_to_line(f.ed.doc->text, selection_primary(&f.ed.doc->selection).head) == 0);
    CHECK(said(&f, "Wrote") && !strstr(f.ed.message, "not formatted"));
    CHECK(test_file_is(&f.check, S(PROBE), S(FORMATTED "\none\ntwo")));
    // The edits are one undo step.
    press(&f, "u");
    CHECK(text_is(&f, PLAIN "\none\ntwo"));
    close_probe(&f);

    // Quitting waits for the save, and the editor quits once the file is written.
    if (!open_formatting(&f, &w, "formatfast", "format-on-save = true")) return;
    change_document(&f, "one");
    command(&f, "wq");
    CHECK(!f.ed.quit && f.ed.language_servers.save_waiting);
    CHECK(await(&f, &w, is_saved) && f.ed.quit);
    CHECK(test_file_is(&f.check, S(PROBE), S(FORMATTED "\none")));
    close_probe(&f);

    // Typing while it waits changes the text it asked about: saved as it is.
    if (!open_formatting(&f, &w, "formatfast", "format-on-save = true")) return;
    change_document(&f, "one");
    command(&f, "w");
    press(&f, "i");
    type(&f, "Z");
    CHECK(await(&f, &w, save_is_over) && said(&f, "not formatted: the text changed"));
    press(&f, "esc");
    CHECK(text_is(&f, PLAIN "\noneZ"));
    close_probe(&f);

    // Every buffer with changes, each by an answer of its own.
    if (!open_formatting(&f, &w, "formatfast", "format-on-save = true")) return;
    CHECK(test_write_file(&f.check, S(SECOND), S(PLAIN)));
    command(&f, "o " SECOND);
    CHECK(f.ed.buffer_count == 2 && await(&f, &w, both_buffers_have_diagnostics));
    change_document(&f, "two");
    command(&f, "bp");
    change_document(&f, "one");
    command(&f, "wa");
    CHECK(await(&f, &w, none_modified) && said(&f, "Wrote 2 buffers"));
    CHECK(test_file_is(&f.check, S(PROBE), S(FORMATTED "\none")));
    CHECK(test_file_is(&f.check, S(SECOND), S(FORMATTED "\ntwo")));
    CHECK(test_remove_tree(&f.check, second, ARRAY_COUNT(second)));
    close_probe(&f);

    // A server that refuses: saved as it is, and said so after.
    if (!open_formatting(&f, &w, "formatfail", "format-on-save = true")) return;
    change_document(&f, "one");
    command(&f, "w");
    CHECK(await(&f, &w, is_saved) && said(&f, "Wrote") && said(&f, "not formatted: syntax error"));
    CHECK(test_file_is(&f.check, S(PROBE), S(PLAIN "\none")));
    close_probe(&f);

    // One that does not answer in time: waited for, and then the same.
    if (!open_formatting(&f, &w, "format", "format-on-save = true")) return;
    change_document(&f, "one");
    command(&f, "w");
    CHECK(f.ed.language_servers.save_waiting && !is_saved(&f));
    CHECK(await(&f, &w, is_saved) && said(&f, "did not answer in time"));
    CHECK(test_file_is(&f.check, S(PROBE), S(PLAIN "\none")));
    CHECK(lsp_client_pending(client_of(&f)) == 0);
    close_probe(&f);

    // The language's word wins over the setting, either way.
    if (!open_formatting(&f, &w, "formatfast", "format-on-save = false")) return;
    command(&f, "set format-on-save true");
    change_document(&f, "one");
    command(&f, "w");
    CHECK(is_saved(&f) && test_file_is(&f.check, S(PROBE), S(PLAIN "\none")));
    close_probe(&f);
}

static bool signature_up(Fixture *f) {
    return f->ed.signature.shown;
}
static bool second_parameter_marked(Fixture *f) {
    return signature_up(f) && f->ed.signature.mark_from == 9;
}
static bool no_signature_waits(Fixture *f) {
    isize i;
    for (i = 0; i < LANGUAGE_SERVERS_SIGNATURES_MAX; i++) {
        if (f->ed.language_servers.signatures[i].ed) return false;
    }
    return true;
}

// Typing a trigger character of the server (or the command) asks what call
// the cursor is in, and the answer is a popup above the cursor, with the
// parameter being written marked; it stays while typing goes on, and goes
// when the cursor leaves the call, on escape, or if the answer comes late. The
// stand-in answers by line: the fifth is a call with two parameters, the
// sixth has two signatures, the seventh none, the eighth an error, and
// the ninth is not answered.
static void test_language_servers_signature(void) {
    static Fixture f;
    Waiting w = {0};
    Grid g;
    ViewCursor cursor = {0, 0, false};

    if (!open_formatting(&f, &w, "signature", "")) return;
    // Put away before the answer: not shown when it comes.
    press(&f, "4 j i");
    type(&f, "f(");
    press(&f, "esc");
    CHECK(await(&f, &w, no_signature_waits) && !f.ed.signature.shown);

    press(&f, "u i");
    type(&f, "f(");
    CHECK(await(&f, &w, signature_up) && signature_is(&f, "f(int a, int b)"));
    CHECK(f.ed.signature.mark_from == 2 && f.ed.signature.mark_to == 7);
    CHECK(draw(&f, &g, &cursor) && cursor.visible && row_has(&g, cursor.y - 2, "f(int a, int b)"));
    CHECK(style_eq(grid_cell_const(&g, cursor.x + 2, cursor.y - 2)->style, f.ed.theme.popup));
    CHECK(style_eq(grid_cell_const(&g, cursor.x + 4, cursor.y - 2)->style, f.ed.theme.popup_active));
    CHECK(style_eq(grid_cell_const(&g, cursor.x + 9, cursor.y - 2)->style, f.ed.theme.popup));
    // It stays as the call is written, and moves its mark on a comma.
    type(&f, "a");
    CHECK(f.ed.signature.shown);
    type(&f, ",");
    CHECK(await(&f, &w, second_parameter_marked) && f.ed.signature.mark_to == 14);
    // A trigger beyond ASCII asks too.
    popup_hide_signature(&f.ed);
    type(&f, "«");
    CHECK(await(&f, &w, signature_up));
    // Closing the call puts it away.
    type(&f, ")");
    CHECK(!f.ed.signature.shown);
    // Escape does too, at once.
    type(&f, "g(");
    CHECK(await(&f, &w, signature_up));
    press(&f, "esc");
    CHECK(!f.ed.signature.shown && f.ed.mode == MODE_NORMAL);

    // Two signatures: the one the server says is meant, its own parameter marked.
    press(&f, "j i");
    type(&f, "g(");
    CHECK(await(&f, &w, signature_up) && signature_is(&f, "g(char c, long d) (2/2)"));
    CHECK(f.ed.signature.mark_from == 10 && f.ed.signature.mark_to == 16);
    // The command asks again, wherever the cursor is in the call.
    popup_hide_signature(&f.ed);
    press(&f, "A-s");
    CHECK(await(&f, &w, signature_up) && signature_is(&f, "g(char c, long d) (2/2)"));
    press(&f, "esc");

    // Nothing to say: nothing is shown, and said so if a command asked.
    press(&f, "j i");
    type(&f, "h(");
    CHECK(await(&f, &w, no_signature_waits) && !f.ed.signature.shown && f.ed.message[0] == 0);
    press(&f, "A-s");
    CHECK(await(&f, &w, has_message) && message_text(&f, "No signature for this call"));
    press(&f, "esc");

    // An error: said only if a command asked.
    press(&f, "j i");
    type(&f, "k(");
    CHECK(await(&f, &w, no_signature_waits) && !f.ed.signature.shown && f.ed.message[0] == 0);
    press(&f, "A-s");
    CHECK(await(&f, &w, has_message) && message_text(&f, "No signature: not a call"));
    press(&f, "esc");

    // Not answered: given up on, and the question is not left waiting.
    press(&f, "j i");
    type(&f, "m(");
    CHECK(!no_signature_waits(&f) && lsp_client_pending(client_of(&f)) == 1);
    CHECK(await(&f, &w, no_signature_waits) && !f.ed.signature.shown);
    CHECK(lsp_client_pending(client_of(&f)) == 0);
    // Not in a call: said, if a command asked.
    press(&f, "esc g g O");
    press(&f, "A-s");
    CHECK(message_text(&f, "not in a call"));
    close_probe(&f);
}

// Completing a word inside a call: the signature and what is said of the item
// selected are each left alone by the other's answers, and leaving insert mode
// puts away both with the menu.
static void test_language_servers_signature_with_menu(void) {
    static Fixture f;
    Waiting w = {0};

    if (!open_formatting(&f, &w, "complete", "")) return;
    press(&f, "3 j o");
    type(&f, "f(");
    CHECK(await(&f, &w, signature_up) && signature_is(&f, "f(int a, int b)"));
    type(&f, "d");
    press(&f, "C-x");
    CHECK(await(&f, &w, menu_up) && choose(&f, "docs") && signature_up(&f));
    wanted_popup = "int docs\n\nresolved docs";
    CHECK(await(&f, &w, popup_is_wanted));
    // A new signature leaves what is said of the item.
    CHECK(language_servers_signature_help(&f.ed) == CX_OK && !no_signature_waits(&f));
    CHECK(await(&f, &w, no_signature_waits) && signature_up(&f) && popup_is(&f, wanted_popup));
    // Another item selected leaves the signature.
    press(&f, "C-n");
    wanted_popup = "resolved delta";
    CHECK(await(&f, &w, popup_is_wanted) && signature_is(&f, "f(int a, int b)"));
    press(&f, "esc");
    CHECK(!f.ed.menu.shown && !f.ed.popup.shown && !f.ed.signature.shown);
    close_probe(&f);
}

// The settings of the language's `config` table reach the server, and are
// what it is told when it asks for them.
static void test_language_servers_settings(void) {
    static Fixture f;
    Waiting w = {0};
    char server[800];

    snprintf(server, sizeof server,
             "language-server = ['%s', 'settings']\n[stand.config]\n"
             "alpha = { beta = 1, name = \"x\" }\nlist = [1, true]",
             TEST_LSP_SERVER_PATH);
    if (!open_probe(&f, &w, server)) return;
    f.ed.use_language_servers = true;
    CHECK(await(&f, &w, has_settings_answer));
    close_probe(&f);
}

// What the server says it is at is in the status line until it is done, and
// what it logged and wrote to its error stream is in :lsp-log, which cannot
// be changed.
static void test_language_servers_progress_and_log(void) {
    static Fixture f;
    Waiting w = {0};
    Grid g;
    ViewCursor cursor = {0, 0, false};
    char server[600];
    isize before;

    snprintf(server, sizeof server, "language-server = ['%s', 'progress']", TEST_LSP_SERVER_PATH);
    if (!open_probe(&f, &w, server)) return;
    f.ed.use_language_servers = true;
    CHECK(await(&f, &w, is_indexing_and_logged));
    CHECK(draw(&f, &g, &cursor) && row_has(&g, 8, ": indexing 3/7 42%"));

    // Saved: the server ends the work, and the status line goes back to saying nothing.
    command(&f, "w");
    CHECK(await(&f, &w, is_not_indexing));
    CHECK(draw(&f, &g, &cursor) && !row_has(&g, 8, "indexing"));

    command(&f, "lsp-log");
    CHECK(f.ed.buffer_count == 2 && f.ed.doc->read_only && f.ed.doc->text.len >= 30);
    CHECK(draw(&f, &g, &cursor));
    CHECK((row_has(&g, 1, "indexed 3 files") && row_has(&g, 2, "cache is cold")) ||
          (row_has(&g, 2, "indexed 3 files") && row_has(&g, 1, "cache is cold")));
    before = f.ed.doc->text.len;
    press(&f, "g g i");
    type(&f, "X");
    press(&f, "esc");
    CHECK(f.ed.doc->text.len == before && f.ed.mode == MODE_NORMAL);
    command(&f, "bc");
    CHECK(f.ed.buffer_count == 1);
    close_probe(&f);
}

// A server that crashes is started again, after a wait that grows, until
// it has crashed too often in a row; and on quitting it is asked to end.
static void test_language_servers_crash(void) {
    static Fixture f;
    Waiting w = {0};
    Grid g;
    ViewCursor cursor = {0, 0, false};
    LanguageServer *s;
    char server[600];

    snprintf(server, sizeof server, "language-server = ['%s', 'fragile']", TEST_LSP_SERVER_PATH);
    if (!open_probe(&f, &w, server)) return;
    f.ed.use_language_servers = true;
    CHECK(await(&f, &w, is_ready) && await(&f, &w, has_two_diagnostics));
    s = f.ed.buffer->server.server;

    // The stand-in dies when told of a save: it is said, and it comes back,
    // with the file open in it again.
    command(&f, "w");
    CHECK(await(&f, &w, is_failed) && message_text(&f, "exit code 4); starting it again"));
    CHECK(s->restarts == 1 && s->restart_timer && draw(&f, &g, &cursor));
    CHECK(row_has(&g, 8, "restarting"));
    CHECK(await(&f, &w, is_ready) && await(&f, &w, has_two_diagnostics));
    CHECK(s->generation == 2 && s->restart_timer == NULL);
    // Again, and stopped while it waits to start: it stays stopped.
    command(&f, "w");
    CHECK(await(&f, &w, is_failed) && s->restarts == 2 && s->restart_timer);
    command(&f, "lsp-stop");
    CHECK(message_text(&f, "is not running") && s->restart_timer == NULL);
    // Started by hand, the count starts afresh; once it has crashed too
    // often in a row, it is left to be started by hand.
    command(&f, "lsp-restart");
    CHECK(await(&f, &w, is_ready) && s->restarts == 0);
    s->restarts = LANGUAGE_SERVERS_RESTARTS_MAX;
    CHECK(await(&f, &w, has_two_diagnostics));
    command(&f, "w");
    CHECK(await(&f, &w, is_failed) && message_text(&f, ":lsp-restart starts it again"));
    CHECK(s->restart_timer == NULL);
    command(&f, "lsp-restart");
    CHECK(await(&f, &w, is_ready));

    // Quitting: asked to end, it does.
    language_servers_quit(&f.ed);
    CHECK(is_stopped(&f));
    close_probe(&f);
}

// A server that does not end when asked to is not waited for long.
static void test_language_servers_quit(void) {
    static Fixture f;
    Waiting w = {0};
    u64 asked;
    char server[600];

    snprintf(server, sizeof server, "language-server = ['%s', 'silent']", TEST_LSP_SERVER_PATH);
    if (!open_probe(&f, &w, server)) return;
    f.ed.use_language_servers = true;
    CHECK(await(&f, &w, is_ready));
    asked = loop_now_ms(f.loop);
    language_servers_quit(&f.ed);
    CHECK(state(&f) == LSP_STOPPING && loop_now_ms(f.loop) - asked < 5000);
    close_probe(&f);
}

// A server is given the time the setting says, or the language's own.
static void test_language_servers_timeout(void) {
    static Fixture f;
    Waiting w = {0};
    char server[600];

    snprintf(server, sizeof server, "language-server = ['%s', 'good']", TEST_LSP_SERVER_PATH);
    if (!open_probe(&f, &w, server)) return;
    command(&f, "set language-server-timeout 9");
    f.ed.use_language_servers = true;
    CHECK(await(&f, &w, is_ready) && f.ed.buffer->server.server->client.timeout_ms == 9000);
    close_probe(&f);

    snprintf(server, sizeof server, "language-server = ['%s', 'good']\ntimeout = 7",
             TEST_LSP_SERVER_PATH);
    if (!open_probe(&f, &w, server)) return;
    command(&f, "set language-server-timeout 9");
    f.ed.use_language_servers = true;
    CHECK(await(&f, &w, is_ready) && f.ed.buffer->server.server->client.timeout_ms == 7000);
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
    test_language_servers_format();
    test_language_servers_format_selections();
    test_language_servers_highlight();
    test_language_servers_workspace_diagnostics();
    test_language_servers_rename();
    test_language_servers_code_actions();
    test_language_servers_rename_edges();
    test_language_servers_format_on_save();
    test_language_servers_signature();
    test_language_servers_signature_with_menu();
    test_language_servers_spelling();
    test_language_servers_stale();
    test_language_servers_hidden();
    test_language_servers_places();
    test_language_servers_hover();
    test_language_servers_document_symbols();
    test_language_servers_workspace_symbols();
    test_language_servers_completion();
    test_language_servers_settings();
    test_language_servers_progress_and_log();
    test_language_servers_crash();
    test_language_servers_quit();
    test_language_servers_timeout();
}
