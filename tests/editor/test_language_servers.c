// Language servers in the editor: the stand-in server (tests/lsp_server.c)
// named in a languages.toml made here, for files of a language made up for
// the test, so that no real server on the machine is ever started.
#include "editor/language_servers.h"

#include "core/path.h"
#include "core/str.h"
#include "platform/file.h"
#include "platform/os.h"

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

// True if field `column` of the picker's item `at` is `want`.
static bool field_is(Fixture *f, isize at, isize column, const char *want) {
    Str field = at < f->ed.picker.count ? picker_item_field(&f->ed.picker.items[at], column)
                                        : (Str){0};
    bool ok = str_eq(field, str_from_cstr(want));
    if (!ok) {
        fprintf(stderr, "  item %d field %d is \"%.*s\"\n", (int)at, (int)column, (int)field.len,
                (const char *)field.ptr);
    }
    return ok;
}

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

// The first server of the document being edited, or NULL.
static LanguageServer *first_server(const Fixture *f) {
    return f->ed.buffer->server.count > 0 ? f->ed.buffer->server.links[0].server : NULL;
}

static LspState state(Fixture *f) {
    LanguageServer *s = first_server(f);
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
static bool has_three_diagnostics(Fixture *f) {
    return f->ed.doc->diagnostics.count == 3;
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
static bool has_notification(Fixture *f) {
    return f->ed.notification_count > 0;
}
// True if the newest notification shown contains `part`.
static bool notice_is(const Fixture *f, const char *part) {
    bool ok = f->ed.notification_count > 0 &&
              strstr(f->ed.notifications[0].message.text, part) != NULL;
    if (!ok) {
        fprintf(stderr, "  notification is \"%s\"\n",
                f->ed.notification_count > 0 ? f->ed.notifications[0].message.text : "");
    }
    return ok;
}
static bool reported(Fixture *f) {
    return f->ed.notification_count > 0 &&
           strstr(f->ed.notifications[0].message.text, "reported") != NULL;
}
// Looks through the messages kept, not at the message line: a notice that
// comes while an error is shown does not take its place there.
static bool was_cancelled(Fixture *f) {
    isize i;
    for (i = 0; i < EDITOR_MESSAGES_KEPT; i++) {
        if (strstr(f->ed.messages[i].text, "cancelled")) return true;
    }
    return false;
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
    const LanguageServer *s = first_server(f);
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
    CHECK(draw(&f, &g, &cursor) && f.ed.buffer->server.count == 0 && f.ed.doc->syntax.language);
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
    // "b" of "int b": a curl in the warning's colour.
    CHECK((grid_cell_const(&g, 5 + 3, 1)->style.attrs & ATTR_UNDERLINES) == ATTR_UNDERCURL);
    CHECK(grid_cell_const(&g, 5 + 3, 1)->style.underline ==
          f.ed.theme.diagnostic[DIAGNOSTIC_WARNING].fg);
    CHECK((grid_cell_const(&g, 5 + 1, 1)->style.attrs & ATTR_UNDERLINES) == 0);
    // Unused and deprecated, as the server tagged it: dim, and struck through.
    CHECK((grid_cell_const(&g, 5 + 3, 1)->style.attrs & (ATTR_DIM | ATTR_STRIKE)) ==
          (ATTR_DIM | ATTR_STRIKE));
    CHECK((grid_cell_const(&g, 5 + 1, 1)->style.attrs & (ATTR_DIM | ATTR_STRIKE)) == 0);
    f.ed.message[0] = 0; // (the hint that a grammar can be had)
    CHECK(draw(&f, &g, &cursor) && row_has(&g, 9, "caf\xC3\xA9 \"q\" [7]"));
    // All of them, to choose from.
    press(&f, "space d d");
    CHECK(f.ed.mode == MODE_PICKER && f.ed.picker.count == 2);
    CHECK(field_is(&f, 1, 0, "2:3") && field_is(&f, 1, 1, "warning") &&
          field_is(&f, 1, 2, "opened as stand [W1]"));
    press(&f, "down enter");
    CHECK(f.ed.mode == MODE_NORMAL && sel_is(&f, "9-12"));
    press(&f, "g g");

    // To the next, and its words with who said them.
    press(&f, "] d");
    CHECK(sel_is(&f, "9-12"));
    CHECK(draw(&f, &g, &cursor) && row_has(&g, 9, "stand-in: opened as stand"));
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
    CHECK(await(&f, &w, has_third_version) && f.ed.buffer->server.links[0].version == 3);
    CHECK(str_starts_with(d->items[0].message, S("v3 change [Y]")));
    // The last of the three places, told first so that the others are
    // still where the server expects them: line 3, after "YXint a;" and
    // "Yint b;".
    CHECK(d->items[0].from == 17);

    // Go to definition: the stand-in says line 7, at the column asked from.
    press(&f, "j l");
    press(&f, "g d");
    CHECK(await(&f, &w, on_line_seven));
    CHECK(f.ed.view->top_line == 3); // 8 rows of text: line 7 centered at row 4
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
    // Picking a reference also centers the view on the chosen line.
    editor_resize(&f.ed, 80, 4);
    press(&f, "g r");
    CHECK(await(&f, &w, in_picker) && f.ed.picker.count == 4);
    press(&f, "down down enter");
    CHECK(f.ed.mode == MODE_NORMAL && f.ed.view->top_line == 1);
    editor_resize(&f.ed, 80, 10);
    command(&f, "format");
    CHECK(message_text(&f, "cannot format"));

    // Saving tells it; the stand-in has something to say about that, which
    // comes as a notification and leaves the message line alone.
    command(&f, "w");
    CHECK(message_text(&f, "Wrote"));
    f.ed.notification_count = 0;
    CHECK(await(&f, &w, has_notification));
    CHECK(notice_is(&f, "saved badly") &&
          f.ed.notifications[0].message.level == MESSAGE_ERROR && message_text(&f, "Wrote"));

    // Stopped, it is gone and what it said with it; restarted, it says it again.
    command(&f, "lsp-stop");
    CHECK(message_text(&f, "Stopping"));
    CHECK(await(&f, &w, is_stopped));
    CHECK(draw(&f, &g, &cursor) && d->count == 0 && row_has(&g, 8, "stopped"));
    press(&f, "g d");
    CHECK(message_text(&f, "is not running"));
    command(&f, "lsp-restart");
    CHECK(await(&f, &w, is_ready) && await(&f, &w, has_two_diagnostics));
    CHECK(first_server(&f) && first_server(&f)->generation == 2 &&
          f.ed.buffer->server.links[0].version == 1);

    // The picker keeps where each diagnostic starts: a list that replaces
    // the one it was made from while it is open does not send it elsewhere.
    {
        isize at = d->items[1].from;
        Diagnostic later[3] = {{.from = 0, .to = 1, .message = S_INIT("a")},
                               {.from = 1, .to = 2, .message = S_INIT("b")},
                               {.from = 0, .to = 0, .message = S_INIT("c")}};
        later[2].from = at;
        later[2].to = at + 1;
        press(&f, "space d d");
        CHECK(f.ed.mode == MODE_PICKER && f.ed.picker.count == 2);
        CHECK(diagnostics_set(&f.ed.doc->diagnostics,
                              (i32)(first_server(&f) - f.ed.language_servers.items), later, 3,
                              f.ed.doc->text.len) == CX_OK);
        press(&f, "down enter");
        CHECK(f.ed.mode == MODE_NORMAL &&
              range_from(selection_primary(&f.ed.doc->selection)) == at);
    }

    // A buffer closed is closed in the server too: no more is heard of it,
    // and with no file left the server is stopped and its place is free.
    command(&f, "bc!");
    CHECK(f.ed.buffer_count == 1 && f.ed.buffer->server.count == 0);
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

// A report may name the file by another name for it, a hard link.
static void test_language_servers_identity(void) {
    static Fixture f;
    Waiting w = {0};
    char server[600];

    snprintf(server, sizeof server, "language-server = ['%s', 'alias']", TEST_LSP_SERVER_PATH);
    if (!open_probe(&f, &w, server)) return;
    CHECK(file_link(&f.check, S(PROBE), S(PROBE ".alias")) == CX_OK);
    f.ed.use_language_servers = true;
    CHECK(await(&f, &w, is_ready) && await(&f, &w, has_two_diagnostics));
    CHECK(file_remove(&f.check, S(PROBE ".alias")) == CX_OK);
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
    f.ed.notification_count = 0;
    press(&f, "i");
    type(&f, "X");
    press(&f, "esc");
    CHECK(await(&f, &w, reported));
    CHECK(f.ed.doc->diagnostics.count == 1 &&
          str_eq(f.ed.doc->diagnostics.items[0].message, S("fresh")));
    close_probe(&f);
}

// Related information is kept on each diagnostic, and a list that cannot
// be read costs that list and not the report. The message under the cursor
// says there are related places; the command goes straight to the only one,
// or offers several in a picker.
static void test_language_servers_related(void) {
    static Fixture f;
    Waiting w = {0};
    Grid g;
    ViewCursor cursor = {0, 0, false};
    const Diagnostics *d;
    char server[600];

    snprintf(server, sizeof server, "language-server = ['%s', 'related']", TEST_LSP_SERVER_PATH);
    if (!open_probe(&f, &w, server)) return;
    f.ed.use_language_servers = true;
    CHECK(await(&f, &w, is_ready) && await(&f, &w, has_three_diagnostics));
    d = &f.ed.doc->diagnostics;
    CHECK(d->items[0].related_count == 2 && d->items[1].related_count == 1);
    CHECK(d->items[2].related_count == 0 && d->items[2].related == NULL);
    CHECK(str_eq(d->items[0].related[1].message, S("and here")) &&
          d->items[0].related[1].location.range.start.line == 2);
    f.ed.message[0] = 0;
    CHECK(draw(&f, &g, &cursor) && row_has(&g, 9, "first (+2 related)"));
    press(&f, "space d r");
    CHECK(f.ed.mode == MODE_PICKER && f.ed.picker.count == 2);
    press(&f, "esc j");
    CHECK(draw(&f, &g, &cursor) && row_has(&g, 9, "second (+1 related)"));
    press(&f, "space d r");
    CHECK(f.ed.mode == MODE_NORMAL &&
          rope_byte_to_line(f.ed.doc->text, range_from(selection_primary(&f.ed.doc->selection))) ==
              2);
    press(&f, "h space d r");
    CHECK(strstr(f.ed.message, "No related places") != NULL);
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
        snprintf(entries_text[i], sizeof entries_text[i], "%.39s=", paths[i]);
        entries[i + 2] = entries_text[i];
        CHECK(test_write_file(&f.check, str_from_cstr(paths[i]), S("x\n")));
        snprintf(line, sizeof line, "o %.39s", paths[i]);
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
    press(&f, "K");
    command(&f, "w");
    CHECK(await(&f, &w, popup_up) && no_question_waits(&f));
    press(&f, "esc K l");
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
    press(&f, "K C-w v");
    command(&f, "w");
    CHECK(await(&f, &w, no_question_waits) && !f.ed.popup.shown);
    close_probe(&f);
}

// Finds ASCII `word` on row `y` of `g` and checks that every cell in it has
// `want_attrs` set, `forbid_attrs` clear, `fg` matching `want_fg` (unless
// COLOR_DEFAULT), and `bg` matching `want_bg`.
static bool popup_word_style(const Grid *g, i32 y, const char *word, u32 want_attrs,
                             u32 forbid_attrs, Color want_fg, Color want_bg) {
    isize n = (isize)strlen(word);
    i32 x, k;
    for (x = 0; x + n <= g->width; x++) {
        for (k = 0; k < n; k++) {
            Str t = grid_cell_text(g, grid_cell_const(g, x + k, y));
            if (t.len != 1 || t.ptr[0] != (u8)word[k]) break;
        }
        if (k < n) continue;
        for (k = 0; k < n; k++) {
            Style s = grid_cell_const(g, x + k, y)->style;
            if ((s.attrs & want_attrs) != want_attrs || (s.attrs & forbid_attrs) != 0 ||
                (want_fg != COLOR_DEFAULT && s.fg != want_fg) || s.bg != want_bg) {
                return false;
            }
        }
        return true;
    }
    fprintf(stderr, "  no \"%s\" on row %d\n", word, (int)y);
    return false;
}

// What the thing under the cursor is, in each form the protocol allows.
static void test_language_servers_hover(void) {
    static Fixture f;
    Waiting w = {0};
    Grid g;
    ViewCursor cursor = {0, 0, false};
    Style code_style = {0};
    char server[600];

    snprintf(server, sizeof server, "language-server = ['%s', 'good']", TEST_LSP_SERVER_PATH);
    if (!open_probe(&f, &w, server)) return;
    f.ed.use_language_servers = true;
    CHECK(await(&f, &w, is_ready) && await(&f, &w, has_two_diagnostics));
    CHECK(theme_style(&f.ed.theme, S("markup.raw"), &code_style));

    // Nothing to say: said so, and no popup.
    f.ed.message[0] = 0;
    press(&f, "K");
    CHECK(await(&f, &w, has_message) && message_text(&f, "No hover information here") &&
          !f.ed.popup.shown);
    // Plain text, in a popup below the cursor.
    press(&f, "j K");
    CHECK(await(&f, &w, popup_up) && popup_is(&f, "plain words"));
    CHECK(draw(&f, &g, &cursor) && row_has(&g, 3, "plain words"));
    // Markdown: parsed into plain text with styled spans on the grid.
    press(&f, "j K");
    CHECK(await(&f, &w, popup_up) &&
          popup_is(&f, "int c;\n\nThe third line, which is said of at such length that no "
                       "popup of eighty columns or fewer holds it in one row."));
    CHECK(draw(&f, &g, &cursor) && row_has(&g, 4, "int c;") && row_has(&g, 6, "The third"));
    CHECK(popup_word_style(&g, 4, "int c;", 0, ATTR_BOLD, code_style.fg, f.ed.theme.popup.bg));
    CHECK(popup_word_style(&g, 6, "third", ATTR_BOLD, 0, f.ed.theme.popup.fg, f.ed.theme.popup.bg));
    CHECK(popup_word_style(&g, 6, "The", 0, ATTR_BOLD, f.ed.theme.popup.fg, f.ed.theme.popup.bg));
    close_probe(&f);

    // The older forms: a string, code in a language, and a list of both.
    snprintf(server, sizeof server, "language-server = ['%s', 'marked']", TEST_LSP_SERVER_PATH);
    if (!open_probe(&f, &w, server)) return;
    f.ed.use_language_servers = true;
    CHECK(await(&f, &w, is_ready) && await(&f, &w, has_two_diagnostics));
    CHECK(theme_style(&f.ed.theme, S("markup.raw"), &code_style));
    press(&f, "K");
    CHECK(await(&f, &w, popup_up) && popup_is(&f, "a string"));
    CHECK(draw(&f, &g, &cursor) && row_has(&g, 2, "a string"));
    CHECK(popup_word_style(&g, 2, "string", 0, ATTR_BOLD, code_style.fg, f.ed.theme.popup.bg));
    CHECK(popup_word_style(&g, 2, "a ", 0, ATTR_BOLD, f.ed.theme.popup.fg, f.ed.theme.popup.bg));
    press(&f, "j K");
    CHECK(await(&f, &w, popup_up) && popup_is(&f, "int b;"));
    press(&f, "j K");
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

        press(&f, "space s s");
        CHECK(await(&f, &w, in_picker) && f.ed.picker.count == 3);
        CHECK(field_is(&f, 0, 0, "Class") && field_is(&f, 0, 1, "Outer") &&
              field_is(&f, 0, 2, "") && field_is(&f, 0, 3, "2"));
        CHECK(field_is(&f, 1, 0, "Method") && field_is(&f, 1, 1, "inner") &&
              field_is(&f, 1, 2, "Outer") && field_is(&f, 1, 3, "4"));
        CHECK(field_is(&f, 2, 0, "Function") && field_is(&f, 2, 1, "top") &&
              field_is(&f, 2, 3, "7"));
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

    press(&f, "space s S");
    wanted_items = 2;
    wanted_first = "alpha";
    CHECK(await(&f, &w, has_wanted_items));
    CHECK(field_is(&f, 0, 0, "Function") && field_is(&f, 0, 3, PROBE ":2"));
    CHECK(field_is(&f, 1, 0, "Struct") && field_is(&f, 1, 1, "omega") &&
          field_is(&f, 1, 2, "lib") && field_is(&f, 1, 3, PROBE ":1"));
    // A filter on a column is the picker's alone: the server is not asked again.
    type(&f, "%kind str");
    CHECK(await(&f, &w, has_wanted_items) && f.ed.language_servers.symbol_query_len == 0);
    CHECK(picker_filter(&f.ed.picker) == CX_OK && f.ed.picker.match_count == 1 &&
          field_is(&f, f.ed.picker.matches[0].item, 1, "omega"));
    press(&f, "C-l");
    type(&f, "x");
    wanted_items = 1;
    wanted_first = "hit_x";
    CHECK(await(&f, &w, has_wanted_items) && field_is(&f, 0, 0, "Variable"));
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
    press(&f, "space s S");
    CHECK(await(&f, &w, one_question_waits));
    f.ed.notification_count = 0;
    type(&f, "a");
    CHECK(await(&f, &w, has_notification) && notice_is(&f, "cancelled") &&
          questions_waiting(&f) == 1);
    CHECK(f.ed.picker.count == 0);
    f.ed.notification_count = 0;
    press(&f, "esc");
    CHECK(await(&f, &w, no_question_waits) && await(&f, &w, has_notification));
    CHECK(notice_is(&f, "cancelled") && f.ed.mode == MODE_NORMAL);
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
    press(&f, "space c h");
    CHECK(await(&f, &w, three_selected) && sel_is(&f, "4-5 11-12* 18-19"));
    cursor_at(&f, 2);
    f.ed.message[0] = 0;
    press(&f, "space c h");
    CHECK(await(&f, &w, has_message) && message_text(&f, "Nothing under the cursor is named"));
    CHECK(sel_is(&f, "2-3"));
    close_probe(&f);

    snprintf(server, sizeof server, "language-server = ['%s', 'slow']", TEST_LSP_SERVER_PATH);
    if (!open_probe(&f, &w, server)) return;
    f.ed.use_language_servers = true;
    CHECK(await(&f, &w, is_ready) && await(&f, &w, has_two_diagnostics));
    cursor_at(&f, 11);
    press(&f, "space c h");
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
    press(&f, "space c h");
    CHECK(message_text(&f, "cannot say where things are named"));
    close_probe(&f);
}

// Whether the document holds the hint the server gives as the answer to its
// `n`th question about inlay hints.
static bool has_answer_hint(Fixture *f, char n) {
    const InlayHints *h = &f->ed.doc->inlay_hints;
    const u8 want[] = {'#', (u8)n, ' '};
    isize i;
    for (i = 0; i < h->count; i++) {
        if (str_eq(h->items[i].text, (Str){want, 3})) return true;
    }
    return false;
}
static bool has_first_hints(Fixture *f) {
    return has_answer_hint(f, '1');
}
static bool has_second_hints(Fixture *f) {
    return has_answer_hint(f, '2');
}
static bool has_third_hints(Fixture *f) {
    return has_answer_hint(f, '3');
}
static bool hints_asked(Fixture *f) {
    return f->ed.language_servers.hints.ed != NULL;
}
static bool hints_not_waiting(Fixture *f) {
    return f->ed.language_servers.hints.ed == NULL;
}

// Inlay hints are asked for once the setting is on, drawn where the server
// says or as near as there is, asked for again after an edit, which drops
// those of the edited line at once, and after ambiguous-width changes, which
// drops them all, and dropped with the setting; an answer about text that
// has changed since is not used.
static void test_language_servers_inlay_hints(void) {
    static Fixture f;
    Waiting w = {0};
    Grid g;
    ViewCursor cursor = {0, 0, false};
    char server[600];

    snprintf(server, sizeof server, "language-server = ['%s', 'hints']", TEST_LSP_SERVER_PATH);
    if (!open_probe(&f, &w, server)) return;
    f.ed.use_language_servers = true;
    CHECK(await(&f, &w, is_ready) && await(&f, &w, has_two_diagnostics));
    CHECK(!hints_asked(&f) && !f.ed.language_servers.hints_timer);
    command(&f, "set inlay-hints true");
    CHECK(await(&f, &w, has_first_hints));
    CHECK(draw(&f, &g, &cursor));
    CHECK(row_has(&g, 0, "int name: a;") && row_has(&g, 1, "int b: int;"));
    CHECK(row_has(&g, 2, "int c; = 3") && row_has(&g, 3, "#1 4") && row_has(&g, 5, "xxxxxxxxxx"));
    cursor_at(&f, 21);
    press(&f, "i");
    type(&f, "3");
    press(&f, "esc");
    CHECK(draw(&f, &g, &cursor) && row_has(&g, 0, "int name: a;") && !row_has(&g, 3, "#1"));
    CHECK(await(&f, &w, has_second_hints));
    CHECK(draw(&f, &g, &cursor) && row_has(&g, 3, "#2 34"));
    command(&f, "set ambiguous-width wide");
    CHECK(draw(&f, &g, &cursor) && f.ed.doc->inlay_hints.count == 0);
    CHECK(await(&f, &w, has_third_hints) && f.ed.doc->inlay_hints.ambiguous_wide);
    command(&f, "toggle inlay-hints");
    CHECK(draw(&f, &g, &cursor) && !row_has(&g, 0, "name:") && f.ed.doc->inlay_hints.count == 0);
    CHECK(!hints_asked(&f) && !f.ed.language_servers.hints_timer);
    close_probe(&f);

    snprintf(server, sizeof server, "language-server = ['%s', 'hintslow']", TEST_LSP_SERVER_PATH);
    if (!open_probe(&f, &w, server)) return;
    f.ed.use_language_servers = true;
    command(&f, "set inlay-hints true");
    CHECK(await(&f, &w, is_ready) && await(&f, &w, hints_asked));
    cursor_at(&f, 21);
    press(&f, "i");
    type(&f, "3");
    press(&f, "esc");
    CHECK(await(&f, &w, hints_not_waiting) && f.ed.doc->inlay_hints.count == 0);
    close_probe(&f);
}

// The tokens of the document being edited.
static const SemanticTokens *tokens_of(const Fixture *f) {
    return &f->ed.doc->semantic_tokens;
}
static u8 scope_named(const Fixture *f, const char *name) {
    return theme_scope_for(&f->ed.theme, str_from_cstr(name));
}
// True if the text `word` on row `y` of `g` is drawn in the colour the theme
// gives source text called `name`, and that is not the colour of plain text.
static bool drawn_as(Fixture *f, const Grid *g, i32 y, const char *word, const char *name) {
    Color want = f->ed.theme.scopes[scope_named(f, name)].style.fg;
    isize n = (isize)strlen(word);
    i32 x, k;
    for (x = 0; x + n <= g->width; x++) {
        for (k = 0; k < n; k++) {
            Str t = grid_cell_text(g, grid_cell_const(g, x + k, y));
            if (t.len != 1 || t.ptr[0] != (u8)word[k]) break;
        }
        if (k < n) continue;
        for (k = 0; k < n; k++) {
            if (grid_cell_const(g, x + k, y)->style.fg != want) {
                fprintf(stderr, "  \"%s\" is %x, not %x\n", word,
                        (unsigned)grid_cell_const(g, x + k, y)->style.fg, (unsigned)want);
                return false;
            }
        }
        return want != f->ed.theme.text.fg;
    }
    fprintf(stderr, "  no \"%s\" on row %d\n", word, (int)y);
    return false;
}
static bool has_both_tokens(Fixture *f) {
    return tokens_of(f)->count == 2;
}
static bool has_changed_tokens(Fixture *f) {
    const SemanticTokens *t = tokens_of(f);
    return t->count == 2 && t->items[1].scope == scope_named(f, "type.builtin");
}
static bool tokens_asked(Fixture *f) {
    isize i;
    for (i = 0; i < LANGUAGE_SERVERS_TOKENS_MAX; i++) {
        if (f->ed.language_servers.tokens[i].ed) return true;
    }
    return false;
}
static bool tokens_answered(Fixture *f) {
    return f->ed.buffer->server.tokens_asked && !tokens_asked(f);
}
static bool stale_answer_kept(Fixture *f) {
    return tokens_of(f)->answer_count == 10;
}
static bool decoding(Fixture *f) {
    return f->ed.buffer->server.tokens_decode != NULL;
}
static bool nothing_decoding(Fixture *f) {
    return f->ed.language_servers.decodes_running == 0;
}
static bool logged(const Fixture *f, const char *part) {
    return str_find((Str){f->ed.log.buf, f->ed.log.len}, str_from_cstr(part)) >= 0;
}

// Semantic tokens are asked for once a document is open, and drawn over the
// tree's colours in the theme's style of what the server calls them; an edit
// drops those it touches at once and has them asked for again, as changes to
// the answer before. An answer about text that has changed since is kept for
// the next to change but not drawn; one that cannot be used is logged and
// leaves none.
static void test_language_servers_semantic_tokens(void) {
    static Fixture f;
    Waiting w = {0};
    Grid g;
    ViewCursor cursor = {0, 0, false};
    char server[600];

    snprintf(server, sizeof server, "language-server = ['%s', 'tokens']", TEST_LSP_SERVER_PATH);
    if (!open_probe(&f, &w, server)) return;
    f.ed.use_language_servers = true;
    CHECK(await(&f, &w, is_ready) && client_of(&f) && client_of(&f)->can_tokens);
    CHECK(client_of(&f) && client_of(&f)->can_tokens_delta);
    CHECK(await(&f, &w, has_both_tokens));
    cursor_at(&f, 21); // off the tokens, whose colours the cursor's would hide
    CHECK(draw(&f, &g, &cursor));
    CHECK(tokens_of(&f)->items[0].scope == scope_named(&f, "keyword"));
    CHECK(tokens_of(&f)->items[1].scope == scope_named(&f, "function.builtin"));
    CHECK(drawn_as(&f, &g, 0, "int", "keyword"));
    CHECK(drawn_as(&f, &g, 6, "seven", "function.builtin"));
    CHECK(str_eq((Str){tokens_of(&f)->answer_id, tokens_of(&f)->answer_id_len}, S("r1")));
    cursor_at(&f, 30);
    press(&f, "i");
    type(&f, "x");
    press(&f, "esc");
    CHECK(tokens_of(&f)->count == 1);
    CHECK(draw(&f, &g, &cursor));
    CHECK(!drawn_as(&f, &g, 6, "s", "function.builtin"));
    CHECK(await(&f, &w, has_changed_tokens) && tokens_of(&f)->items[1].from == 29);
    CHECK(tokens_of(&f)->items[1].to == 34);
    command(&f, "theme terminal");
    CHECK(tokens_of(&f)->count == 0);
    CHECK(await(&f, &w, has_changed_tokens));
    cursor_at(&f, 21);
    CHECK(draw(&f, &g, &cursor) && drawn_as(&f, &g, 0, "int", "keyword"));
    command(&f, "set semantic-tokens false");
    CHECK(draw(&f, &g, &cursor) && tokens_of(&f)->count == 0 && tokens_of(&f)->answer_count == 0);
    CHECK(!drawn_as(&f, &g, 0, "int", "keyword"));
    command(&f, "set semantic-tokens true");
    CHECK(await(&f, &w, has_both_tokens) &&
          tokens_of(&f)->items[1].scope == scope_named(&f, "function.builtin"));
    CHECK(draw(&f, &g, &cursor) && drawn_as(&f, &g, 0, "int", "keyword"));
    close_probe(&f);

    snprintf(server, sizeof server, "language-server = ['%s', 'tokensslow']", TEST_LSP_SERVER_PATH);
    if (!open_probe(&f, &w, server)) return;
    f.ed.use_language_servers = true;
    CHECK(await(&f, &w, is_ready) && await(&f, &w, tokens_asked));
    cursor_at(&f, 0);
    press(&f, "i");
    type(&f, "x");
    press(&f, "esc");
    CHECK(await(&f, &w, stale_answer_kept) && tokens_of(&f)->count == 0);
    close_probe(&f);

    snprintf(server, sizeof server, "language-server = ['%s', 'tokensbad']", TEST_LSP_SERVER_PATH);
    if (!open_probe(&f, &w, server)) return;
    f.ed.use_language_servers = true;
    CHECK(await(&f, &w, is_ready) && await(&f, &w, tokens_answered));
    CHECK(tokens_of(&f)->count == 0 && tokens_of(&f)->answer_count == 0);
    CHECK(logged(&f, "were not used"));
    close_probe(&f);

    // A large answer is decoded on a worker. One whose text the server has
    // been told has changed while it was decoded is dropped when it is done;
    // the next, about the text as it is, is used.
    snprintf(server, sizeof server, "language-server = ['%s', 'tokensmany']", TEST_LSP_SERVER_PATH);
    if (!open_probe(&f, &w, server)) return;
    f.ed.use_language_servers = true;
    CHECK(await(&f, &w, is_ready) && await(&f, &w, decoding));
    cursor_at(&f, 30);
    press(&f, "i");
    type(&f, "x");
    press(&f, "esc");
    CHECK(draw(&f, &g, &cursor)); // tells the server
    CHECK(await(&f, &w, nothing_decoding) && tokens_of(&f)->count == 0);
    CHECK(await(&f, &w, has_both_tokens) && tokens_of(&f)->items[1].from == 29);
    close_probe(&f);
}

// Incoming and outgoing calls of what is at the cursor are offered in a
// picker of kind, name, detail and place; the item the server gave is handed
// back to it whole.
static void test_language_servers_calls(void) {
    static Fixture f;
    Waiting w = {0};
    char server[600];

    snprintf(server, sizeof server, "language-server = ['%s', 'calls']", TEST_LSP_SERVER_PATH);
    if (!open_probe(&f, &w, server)) return;
    f.ed.use_language_servers = true;
    CHECK(await(&f, &w, is_ready) && await(&f, &w, has_two_diagnostics));
    press(&f, "space c C i");
    CHECK(await(&f, &w, in_picker) && f.ed.picker.count == 2);
    CHECK(field_is(&f, 0, 0, "Function") && field_is(&f, 0, 1, "caller") &&
          field_is(&f, 0, 2, "void caller(void)") && field_is(&f, 0, 3, PROBE ":4"));
    CHECK(field_is(&f, 1, 3, PROBE ":5") && selected_is_at(&f, 3));
    press(&f, "down");
    CHECK(selected_is_at(&f, 4));
    press(&f, "enter");
    wanted_line = 4;
    CHECK(f.ed.mode == MODE_NORMAL && on_wanted_line(&f));

    press(&f, "space c C o");
    CHECK(await(&f, &w, in_picker) && f.ed.picker.count == 1);
    CHECK(field_is(&f, 0, 0, "Method") && field_is(&f, 0, 1, "callee") && field_is(&f, 0, 2, "") &&
          field_is(&f, 0, 3, PROBE ":6") && selected_is_at(&f, 5));
    press(&f, "esc");
    close_probe(&f);

    snprintf(server, sizeof server, "language-server = ['%s', 'good']", TEST_LSP_SERVER_PATH);
    if (!open_probe(&f, &w, server)) return;
    f.ed.use_language_servers = true;
    CHECK(await(&f, &w, is_ready));
    press(&f, "space c C o");
    CHECK(f.ed.mode == MODE_NORMAL && strstr(f.ed.message, "cannot find calls"));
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
    Range many[10] = {{0, 1, -1},   {2, 3, -1},   {4, 5, -1},   {7, 8, -1},   {9, 10, -1},
                      {11, 12, -1}, {14, 15, -1}, {16, 17, -1}, {18, 19, -1}, {21, 22, -1}};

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

    // More selections than questions may wait at once: asked in groups as
    // answers come in, and made together.
    snprintf(server, sizeof server, "language-server = ['%s', 'formatfast']",
             TEST_LSP_SERVER_PATH);
    if (!open_probe(&f, &w, server)) return;
    f.ed.use_language_servers = true;
    CHECK(await(&f, &w, is_ready) && await(&f, &w, has_two_diagnostics));
    CHECK(editor_select(&f.ed, many, 10, 0) == CX_OK);
    press(&f, "=");
    CHECK(questions_waiting(&f) == LANGUAGE_SERVERS_QUESTIONS_MAX);
    CHECK(await(&f, &w, no_question_waits));
    CHECK(text_is(&f, "[0:0-0:1]n[0:2-0:3] [0:4-0:5];\n[1:0-1:1]n[1:2-1:3] [1:4-1:5];\n"
                      "[2:0-2:1]n[2:2-2:3] [2:4-2:5];\n[3:0-3:1]\n5\n6\n7 seven\n8\n"));
    press(&f, "u");
    CHECK(text_is(&f, original));
    close_probe(&f);

    // One answer refused with others waiting: those are called off at the
    // server, and those not yet asked never are.
    snprintf(server, sizeof server, "language-server = ['%s', 'formatmute']",
             TEST_LSP_SERVER_PATH);
    if (!open_probe(&f, &w, server)) return;
    f.ed.use_language_servers = true;
    CHECK(await(&f, &w, is_ready) && await(&f, &w, has_two_diagnostics));
    CHECK(editor_select(&f.ed, many, 10, 0) == CX_OK);
    press(&f, "=");
    CHECK(questions_waiting(&f) == LANGUAGE_SERVERS_QUESTIONS_MAX);
    CHECK(await(&f, &w, no_question_waits) && text_is(&f, original));
    CHECK(f.ed.language_servers.format_sequence == 0);
    CHECK(message_text(&f, "Cannot format: syntax error"));
    CHECK(await(&f, &w, was_cancelled));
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
// True if some item of the document's diagnostics has exactly this message.
static bool diagnostic_says(const Fixture *f, const char *message) {
    const Diagnostics *d = &f->ed.doc->diagnostics;
    isize i;
    for (i = 0; i < d->count; i++) {
        if (str_eq(d->items[i].message, str_from_cstr(message))) return true;
    }
    return false;
}
static bool says_pulled_v1(Fixture *f) {
    return diagnostic_says(f, "pulled v1");
}
static bool says_pulled_v2(Fixture *f) {
    return diagnostic_says(f, "pulled v2");
}
static bool says_pulled_v2_and_pushed_v2(Fixture *f) {
    return f->ed.doc->diagnostics.count == 2 && diagnostic_says(f, "pulled v2") &&
           !diagnostic_says(f, "pulled v1");
}
static bool was_told_unchanged(Fixture *f) {
    isize i;
    for (i = 0; i < f->ed.notification_count; i++) {
        if (strstr(f->ed.notifications[i].message.text, "unchanged")) return true;
    }
    return false;
}
// The version of the text asked about by the one pull question waiting, or -1
// if none or several wait.
static i64 pull_waiting_version(const Fixture *f) {
    const LanguageServers *all = &f->ed.language_servers;
    i64 version = -1;
    isize i, n = 0;
    for (i = 0; i < LANGUAGE_SERVERS_PULLS_MAX; i++) {
        if (all->pulls[i].ed) {
            version = all->pulls[i].version;
            n++;
        }
    }
    return n == 1 ? version : -1;
}
static bool pull_waits_for_v1(Fixture *f) {
    return pull_waiting_version(f) == 1;
}
static bool pull_waits_for_v2(Fixture *f) {
    return pull_waiting_version(f) == 2;
}
static bool pull_was_answered(Fixture *f) {
    const BufferServer *bs = &f->ed.buffer->server;
    isize i, waiting = 0;
    for (i = 0; i < LANGUAGE_SERVERS_PULLS_MAX; i++) {
        waiting += f->ed.language_servers.pulls[i].ed != NULL;
    }
    return bs->count > 0 && bs->links[0].pull_known && waiting == 0;
}

// A server that is asked what is wrong with a document, besides one that
// says it unasked: each is asked on its own after the document is opened and
// after each change, and its answer replaces only its own items; what the
// answer says of other documents goes where pushed reports go; asked again
// (the server says so when a document is saved) it is sent the id of its last
// answer and, saying nothing has changed, leaves its items.
static void test_language_servers_pull_diagnostics(void) {
    static Fixture f;
    Waiting w = {0};
    char server[800];
    const LspClient *pulling;

    snprintf(server, sizeof server, "language-servers = [['%s', 'pull'], ['%s', 'good']]",
             TEST_LSP_SERVER_PATH, TEST_LSP_SERVER_PATH);
    if (!open_probe(&f, &w, server)) return;
    f.ed.use_language_servers = true;
    CHECK(await(&f, &w, says_pulled_v1) && await(&f, &w, has_three_diagnostics));
    pulling = client_of(&f);
    CHECK(pulling && pulling->can_pull_diagnostics);
    CHECK(f.ed.buffer->server.links[0].server->closed.count == 1);
    CHECK(f.ed.buffer->server.links[0].pull_id_len == 2);

    press(&f, "i");
    type(&f, "X");
    press(&f, "esc");
    CHECK(await(&f, &w, says_pulled_v2_and_pushed_v2));

    command(&f, "w");
    CHECK(await(&f, &w, was_told_unchanged));
    CHECK(f.ed.doc->diagnostics.count == 2 && diagnostic_says(&f, "pulled v2"));
    close_probe(&f);
}

// A server that cannot answer now and says so is asked once more; one that
// answers with an error is not asked again for that text, and the editor
// goes on.
static void test_language_servers_pull_failures(void) {
    static Fixture f;
    Waiting w = {0};
    char server[600];

    snprintf(server, sizeof server, "language-server = ['%s', 'pullretry']", TEST_LSP_SERVER_PATH);
    if (!open_probe(&f, &w, server)) return;
    f.ed.use_language_servers = true;
    CHECK(await(&f, &w, says_pulled_v1));
    close_probe(&f);

    snprintf(server, sizeof server, "language-server = ['%s', 'pullerror']", TEST_LSP_SERVER_PATH);
    if (!open_probe(&f, &w, server)) return;
    f.ed.use_language_servers = true;
    CHECK(await(&f, &w, pull_was_answered));
    CHECK(f.ed.doc->diagnostics.count == 0 && state(&f) == LSP_READY);
    close_probe(&f);
}

// An answer about the text as it was before a change is dropped; the one
// asked after the change is used.
static void test_language_servers_pull_late(void) {
    static Fixture f;
    Waiting w = {0};
    char server[600];

    snprintf(server, sizeof server, "language-server = ['%s', 'pullslow']", TEST_LSP_SERVER_PATH);
    if (!open_probe(&f, &w, server)) return;
    f.ed.use_language_servers = true;
    CHECK(await(&f, &w, pull_waits_for_v1));
    press(&f, "i");
    type(&f, "X");
    press(&f, "esc");
    CHECK(await(&f, &w, pull_waits_for_v2));
    CHECK(f.ed.doc->diagnostics.count == 0);
    command(&f, "w");
    CHECK(await(&f, &w, says_pulled_v2));
    CHECK(f.ed.doc->diagnostics.count == 1);
    close_probe(&f);
}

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
    press(&f, "space d D");
    CHECK(f.ed.mode == MODE_PICKER && f.ed.picker.count == 4);
    CHECK(field_is(&f, 1, 0, PROBE ":2:3") && field_is(&f, 1, 1, "warning") &&
          field_is(&f, 1, 2, "opened as stand [W1]"));
    CHECK(field_is(&f, 2, 0, "celix_lsp_probe2.stand:1:1") && field_is(&f, 2, 1, "error") &&
          field_is(&f, 2, 2, "caf\xC3\xA9 \"q\" [7]"));
    press(&f, "down enter");
    CHECK(f.ed.mode == MODE_NORMAL && f.ed.buffer == f.ed.buffers[0] && sel_is(&f, "9-12"));
    press(&f, "C-o");
    CHECK(f.ed.buffer == f.ed.buffers[1]);
    CHECK(test_remove_tree(&f.check, second, ARRAY_COUNT(second)));
    close_probe(&f);
}

static isize closed_kept(Fixture *f) {
    const LanguageServer *s = first_server(f);
    return s ? s->closed.count : -1;
}
static bool keeps_one_closed(Fixture *f) {
    return closed_kept(f) == 1;
}
static bool keeps_none_closed(Fixture *f) {
    return closed_kept(f) == 0;
}
static bool not_pulling(Fixture *f) {
    const LanguageServer *s = first_server(f);
    return s && !s->pulling;
}
static bool lists_five(Fixture *f) {
    return f->ed.mode == MODE_PICKER && f->ed.picker.count == 5;
}

// `space D` lists too what a server says of files that are not open, and
// what it says across the project when asked; choosing one opens its file
// there. Opened, the file's document takes over; stopped, the server's word
// goes with it.
static void test_language_servers_closed_diagnostics(void) {
    static Fixture f;
    Waiting w = {0};
    PickerPlace place;
    char server[600];
    const char *const others[] = {"celix_lsp_far.stand="};

    snprintf(server, sizeof server, "language-server = ['%s', 'workspace']", TEST_LSP_SERVER_PATH);
    if (!open_probe(&f, &w, server)) return;
    CHECK(test_write_file(&f.check, S("celix_lsp_far.stand"), S("int a;\nint b;\n")));
    f.ed.use_language_servers = true;
    CHECK(await(&f, &w, has_two_diagnostics) && await(&f, &w, keeps_one_closed));
    // After the open document's, its message on one line, its column as the
    // server counts. The server's refusal to say more changes nothing.
    press(&f, "space d D");
    CHECK(f.ed.mode == MODE_PICKER && f.ed.picker.count == 3);
    CHECK(field_is(&f, 2, 0, "celix_lsp_far.stand:2:5") && field_is(&f, 2, 1, "error") &&
          field_is(&f, 2, 2, "far away [F1]"));
    CHECK(await(&f, &w, not_pulling) && f.ed.picker.count == 3 && closed_kept(&f) == 1);
    CHECK(f.ed.picker.place(&f.ed, &f.ed.picker.items[2], &place) == CX_OK && place.line == 1 &&
          place.buffer_id == 0 && str_ends_with(place.path, S("celix_lsp_far.stand")));
    press(&f, "down down enter");
    CHECK(f.ed.mode == MODE_NORMAL && f.ed.buffer_count == 2 && sel_is(&f, "11-12"));
    CHECK(await(&f, &w, keeps_none_closed) && await(&f, &w, has_two_diagnostics));
    press(&f, "C-o");
    CHECK(f.ed.buffer == f.ed.buffers[0]);
    // Answered this time while the picker is open: a file not kept before is
    // added, and the open document's report passed over.
    press(&f, "space d D");
    CHECK(f.ed.mode == MODE_PICKER && f.ed.picker.count == 4);
    CHECK(await(&f, &w, lists_five) && closed_kept(&f) == 1);
    CHECK(field_is(&f, 4, 0, "celix_lsp_pulled.stand:1:1") && field_is(&f, 4, 1, "warning") &&
          field_is(&f, 4, 2, "pulled"));
    press(&f, "esc");
    command(&f, "lsp-stop");
    CHECK(await(&f, &w, is_stopped) && closed_kept(&f) == 0);
    CHECK(test_remove_tree(&f.check, others, ARRAY_COUNT(others)));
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
    press(f, "space c r");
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
    CHECK(message_text(&f, "nothing changed: its edits to 'celix_lsp_other.stand' overlap"));
    CHECK(f.ed.buffer_count == 1 && text_is(&f, original));
    // A file to be created, and edits for a version older than the text.
    rename_at(&f, &w, 18, "old", "x");
    CHECK(message_text(&f, "it would create a file, which celix does not do"));
    rename_at(&f, &w, 21, "old", "x");
    CHECK(message_text(&f, "an edit is for an older text of " PROBE) && text_is(&f, original));
    // Nothing there to rename.
    cursor_at(&f, 23);
    f.ed.message[0] = 0;
    press(&f, "space c r");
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
    press(&f, "space c r");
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
    press(&f, "x x space c a");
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
    press(&f, "g g space c a");
    CHECK(await(&f, &w, menu_up) && choose(&f, "Make it long"));
    press(&f, "enter");
    CHECK(await(&f, &w, starts_with_long));
    CHECK(text_is(&f, "long a;\nint b;\nint c;\n4\n5\n6\n7 seven\n8\n"));
    press(&f, "u");

    // Its command is run, and the server's edits made.
    press(&f, "g g space c a");
    CHECK(await(&f, &w, menu_up) && choose(&f, "Run a command"));
    press(&f, "enter");
    CHECK(await(&f, &w, starts_with_comment));
    CHECK(text_is(&f, "// ran\nint a;\nint b;\nint c;\n4\n5\n6\n7 seven\n8\n"));
    press(&f, "u");

    // The commands a server lists can be asked for by name or chosen from a
    // list; one it does not list, or arguments that are not an array, are said.
    command(&f, "lsp-workspace-command celix.nothing");
    CHECK(message_text(&f, "lists the command celix.nothing"));
    command(&f, "lsp-workspace-command celix.run {}");
    CHECK(message_text(&f, "JSON array"));
    command(&f, "lsp-workspace-command");
    CHECK(f.ed.mode == MODE_PICKER && f.ed.picker.count == 1 &&
          str_eq(f.ed.picker.items[0].text, S("celix.run")));
    press(&f, "esc");

    // Neither: asked about again, and the edits it then has are made.
    press(&f, "g g space c a");
    CHECK(await(&f, &w, menu_up) && choose(&f, "Resolve me"));
    press(&f, "enter");
    CHECK(await(&f, &w, second_line_long));
    CHECK(text_is(&f, "int a;\nlong b;\nint c;\n4\n5\n6\n7 seven\n8\n"));
    press(&f, "u");
    CHECK(text_is(&f, original));

    // None.
    cursor_at(&f, 21);
    f.ed.message[0] = 0;
    press(&f, "space c a");
    CHECK(await(&f, &w, has_message) && message_text(&f, "No code actions"));

    // An answer to text that has changed since is dropped.
    cursor_at(&f, 23);
    press(&f, "space c a");
    CHECK(questions_waiting(&f) == 1);
    press(&f, "i");
    type(&f, "X");
    press(&f, "esc");
    CHECK(await(&f, &w, no_question_waits) && !f.ed.menu.shown);
    close_probe(&f);
}

static const CodeLenses *lenses_of(const Fixture *f) {
    return &f->ed.doc->code_lenses;
}
static bool has_lenses(Fixture *f) {
    return lenses_of(f)->count > 0;
}
static bool lenses_resolved(Fixture *f) {
    const CodeLenses *l = lenses_of(f);
    return l->count == 2 && l->items[1].title.len > 0;
}

// Code lenses are asked for once a document is open and drawn after their
// lines; one without a command has it asked for when it is on screen, and one
// at a place that cannot be is skipped. The lens on the cursor's line is run,
// and its command's edits made; an edit drops the lenses of the lines it
// touches. They can be listed, and turned off.
static void test_language_servers_code_lens(void) {
    static Fixture f;
    Waiting w = {0};
    Grid g;
    ViewCursor cursor = {0, 0, false};
    char server[600];

    snprintf(server, sizeof server, "language-server = ['%s', 'lens']", TEST_LSP_SERVER_PATH);
    if (!open_probe(&f, &w, server)) return;
    f.ed.use_language_servers = true;
    CHECK(await(&f, &w, is_ready) && client_of(&f)->can_code_lens);
    CHECK(client_of(&f)->can_resolve_code_lens);
    CHECK(await(&f, &w, lenses_resolved) && lenses_of(&f)->items[1].pos == 14);
    CHECK(str_eq(lenses_of(&f)->items[0].title, S("Run")));
    CHECK(draw(&f, &g, &cursor) && row_has(&g, 0, "Run") && row_has(&g, 2, "2 references"));

    press(&f, "space c L p");
    CHECK(in_picker(&f) && f.ed.picker.count == 2);
    press(&f, "esc");
    cursor_at(&f, 7);
    press(&f, "space c L l");
    CHECK(message_text(&f, "No code lens"));

    cursor_at(&f, 0);
    press(&f, "space c L l");
    CHECK(await(&f, &w, starts_with_comment));
    CHECK(text_is(&f, "// ran\nint a;\nint b;\nint c;\n4\n5\n6\n7 seven\n8\n"));
    CHECK(lenses_of(&f)->count == 1 && lenses_of(&f)->items[0].pos == 21);

    command(&f, "set code-lens false");
    CHECK(draw(&f, &g, &cursor) && lenses_of(&f)->count == 0 && !row_has(&g, 3, "references"));
    close_probe(&f);

    // A lens given without a command by a server that does not offer to
    // resolve lenses can never have one: it is not kept.
    w = (Waiting){0};
    snprintf(server, sizeof server, "language-server = ['%s', 'lensplain']", TEST_LSP_SERVER_PATH);
    if (!open_probe(&f, &w, server)) return;
    f.ed.use_language_servers = true;
    CHECK(await(&f, &w, has_lenses) && !client_of(&f)->can_resolve_code_lens);
    CHECK(lenses_of(&f)->count == 1 && str_eq(lenses_of(&f)->items[0].title, S("Run")));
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
    press(f, "g e i down end");
    type(f, "\n");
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
    CommandContext cc;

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
    cc = command_context(&f.ed);
    CHECK(language_servers_signature_help(&cc) == CX_OK && !no_signature_waits(&f));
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

    // Saved: the server ends the work, and the status line goes back to
    // saying nothing; a notification in the corner says it is done.
    command(&f, "w");
    CHECK(await(&f, &w, is_not_indexing) && notice_is(&f, ": indexing done"));
    CHECK(draw(&f, &g, &cursor) && !row_has(&g, 8, "indexing") &&
          row_has(&g, 0, "indexing done"));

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
    s = first_server(&f);

    // The stand-in dies when told of a save: it is said, and it comes back,
    // with the file open in it again.
    command(&f, "w");
    CHECK(await(&f, &w, is_failed) && message_text(&f, "exit code 4); starting it again"));
    CHECK(s->restarts == 1 && s->restart_timer);
    CHECK(draw(&f, &g, &cursor));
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
    CHECK(await(&f, &w, is_ready) && first_server(&f) &&
          first_server(&f)->client.timeout_ms == 9000);
    close_probe(&f);

    snprintf(server, sizeof server, "language-server = ['%s', 'good']\ntimeout = 7",
             TEST_LSP_SERVER_PATH);
    if (!open_probe(&f, &w, server)) return;
    command(&f, "set language-server-timeout 9");
    f.ed.use_language_servers = true;
    CHECK(await(&f, &w, is_ready) && first_server(&f) &&
          first_server(&f)->client.timeout_ms == 7000);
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
    CHECK(first_server(&f) && first_server(&f)->start_failed);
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

// Whose diagnostic the document's `i`th is: the place in the list of servers
// of the server that said it.
static isize said_by(const Fixture *f, isize i) {
    const LanguageServer *s = f->ed.language_servers.items + f->ed.doc->diagnostics.items[i].owner;
    return s == f->ed.buffer->server.links[0].server ? 0 : 1;
}
static bool has_four_diagnostics(Fixture *f) {
    return f->ed.doc->diagnostics.count == 4;
}
static bool each_said_v2(Fixture *f) {
    const Diagnostics *d = &f->ed.doc->diagnostics;
    return d->count == 2 && said_by(f, 0) != said_by(f, 1) &&
           str_starts_with(d->items[0].message, S("v2")) &&
           str_starts_with(d->items[1].message, S("v2"));
}
static bool only_first_has_said(Fixture *f) {
    return f->ed.doc->diagnostics.count == 1 && said_by(f, 0) == 0;
}

// A language with two servers, each counting along a line its own way (the
// first in UTF-16, not able to find anything; the second in UTF-8, dying when
// told of a save): the document is open in both, both are told of each change
// as each wants it, a question goes to the first that can answer it, and what
// each says is wrong is placed as it counts, kept apart and shown together.
// One that crashes takes its own diagnostics with it, and the other goes on.
// Each can be named in :lsp-restart and :lsp-log.
static void test_language_servers_several(void) {
    static Fixture f;
    Waiting w = {0};
    Arena a;
    Str link = {0}, full = {0}, name;
    LanguageServer *first, *second;
    const Diagnostics *d;
    StrBuf line;
    char *servers = NULL, *restart = NULL, *log = NULL;
    u32 generation;
    Status gone;

    CHECK(arena_init(&a, KB(64)) == CX_OK);
    CHECK(str_concat(&a, S("celix_lsp_second"),
                     str_ends_with(S(TEST_LSP_SERVER_PATH), S(".exe")) ? S(".exe") : (Str){0},
                     &link) == CX_OK);
    gone = file_remove(&a, link); // what a run before may have left
    CHECK(gone == CX_OK || gone == CX_ERR_NOT_FOUND);
    CHECK(file_link(&a, S(TEST_LSP_SERVER_PATH), link) == CX_OK);
    CHECK(os_full_path(&a, link, &full) == CX_OK);
    name = path_base(full);
    strbuf_init(&line, &a);
    CHECK(strbuf_appendf(&line, "language-servers = [['%.*s', 'utf16'], ['%s', 'fragile']]",
                         (int)full.len, (const char *)full.ptr, TEST_LSP_SERVER_PATH) == CX_OK &&
          str_to_cstr(&a, strbuf_str(&line), &servers) == CX_OK);
    strbuf_clear(&line);
    CHECK(strbuf_appendf(&line, "lsp-restart %.*s", (int)name.len, (const char *)name.ptr) ==
              CX_OK &&
          str_to_cstr(&a, strbuf_str(&line), &restart) == CX_OK);
    strbuf_clear(&line);
    CHECK(strbuf_appendf(&line, "lsp-log %.*s", (int)name.len, (const char *)name.ptr) == CX_OK &&
          str_to_cstr(&a, strbuf_str(&line), &log) == CX_OK);
    if (!servers || !restart || !log || !open_probe(&f, &w, servers)) return;
    CHECK(test_write_file(&f.check, S(PROBE), S("int a;\n\xCE\xB1\xCE\xB2 b;\nint c;\n4\n5\n6\n7 seven\n8\n")));
    command(&f, "reload");
    f.ed.use_language_servers = true;
    CHECK(await(&f, &w, has_four_diagnostics) && f.ed.buffer->server.count == 2);
    first = f.ed.buffer->server.links[0].server;
    second = f.ed.buffer->server.links[1].server;
    d = &f.ed.doc->diagnostics;
    // Both say the warning is from the third to the sixth unit of the second
    // line, " b;" after two letters of two bytes each: in UTF-16, from byte 11;
    // in UTF-8, from byte 9.
    CHECK(d->items[2].from == 9 && d->items[2].to == 12 && said_by(&f, 2) == 1);
    CHECK(d->items[3].from == 11 && d->items[3].to == 14 && said_by(&f, 3) == 0);

    // A change: the first is sent the whole text, the second the change; the
    // report of each replaces only what it said before.
    press(&f, "i");
    type(&f, "X");
    press(&f, "esc");
    CHECK(await(&f, &w, each_said_v2));
    CHECK(f.ed.buffer->server.links[0].version == 2 && f.ed.buffer->server.links[1].version == 2);
    CHECK(str_starts_with(d->items[said_by(&f, 0) == 0 ? 0 : 1].message, S("v2 whole")));

    // The first cannot find definitions; the second can, and is asked.
    press(&f, "j g d");
    CHECK(await(&f, &w, on_line_seven));

    // The second dies when told of a save: its diagnostics go and the first's
    // stay, with the first still running; started again, it says its own again.
    command(&f, "w");
    CHECK(await(&f, &w, only_first_has_said) && first->client.state == LSP_READY);
    CHECK(await(&f, &w, has_three_diagnostics) && second->client.state == LSP_READY);

    // Named, only that one starts again.
    generation = second->generation;
    command(&f, restart);
    CHECK(first->generation == 2 && second->generation == generation);
    CHECK(await(&f, &w, has_four_diagnostics));
    command(&f, log);
    CHECK(message_text(&f, "has logged nothing"));
    command(&f, "lsp-stop nothing-so-called");
    CHECK(message_text(&f, "called nothing-so-called"));

    close_probe(&f);
    CHECK(file_remove(&a, link) == CX_OK);
    arena_destroy(&a);
}

// Two languages that name the same server share one run of it, which is told
// each document's own language.
static void test_language_servers_shared(void) {
    static Fixture f;
    Waiting w = {0};
    char server[1400];
    const char *const second[] = {"celix_lsp_probe.other="};

    snprintf(server, sizeof server,
             "language-server = ['%s', 'good']\n"
             "[other]\nfile-types = [\"other\"]\nlanguage-server = ['%s', 'good']",
             TEST_LSP_SERVER_PATH, TEST_LSP_SERVER_PATH);
    if (!open_probe(&f, &w, server)) return;
    CHECK(test_write_file(&f.check, S("celix_lsp_probe.other"), S("int a;\nint b;\n")));
    command(&f, "o celix_lsp_probe.other");
    f.ed.use_language_servers = true;
    CHECK(await(&f, &w, both_buffers_have_diagnostics));
    CHECK(f.ed.buffers[0]->server.links[0].server == f.ed.buffers[1]->server.links[0].server);
    CHECK(str_eq(f.ed.buffers[0]->doc.diagnostics.items[1].message, S("opened as stand [W1]")));
    CHECK(str_eq(f.ed.buffers[1]->doc.diagnostics.items[1].message, S("opened as other [W1]")));
    CHECK(test_remove_tree(&f.check, second, ARRAY_COUNT(second)));
    close_probe(&f);
}

void test_language_servers(void) {
    test_language_servers_several();
    test_language_servers_shared();
    test_language_servers_none();
    test_language_servers_missing();
    test_language_servers_conversation();
    test_language_servers_late();
    test_language_servers_windows();
    test_language_servers_format();
    test_language_servers_format_selections();
    test_language_servers_highlight();
    test_language_servers_inlay_hints();
    test_language_servers_semantic_tokens();
    test_language_servers_calls();
    test_language_servers_pull_diagnostics();
    test_language_servers_pull_failures();
    test_language_servers_pull_late();
    test_language_servers_workspace_diagnostics();
    test_language_servers_closed_diagnostics();
    test_language_servers_rename();
    test_language_servers_code_actions();
    test_language_servers_code_lens();
    test_language_servers_rename_edges();
    test_language_servers_format_on_save();
    test_language_servers_signature();
    test_language_servers_signature_with_menu();
    test_language_servers_spelling();
    test_language_servers_identity();
    test_language_servers_stale();
    test_language_servers_related();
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
