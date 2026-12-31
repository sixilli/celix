#include "lsp/client.h"

#include "core/str.h"
#include "lsp/uri.h"
#include "platform/os.h"

#include "test.h"

// The stand-in server (tests/lsp_server.c), and how long to wait for it
// before deciding it will never do what is waited for.
#define SERVER S(TEST_LSP_SERVER_PATH)
#define PATIENCE_MS 20000
// The client's own time limit for the server: one it will not reach, and
// one short enough to wait out, long enough for the stand-in to start.
#define LIMIT_MS 20000
#define SHORT_LIMIT_MS 1000

// Everything a client told the test, kept for looking at afterwards.
typedef struct Seen {
    Loop *loop;
    // Events.
    int states;
    LspState state_log[8];
    int diagnostics;
    char diag_uri[512];
    isize diag_count;
    LspDiagnostic diag[4];
    char diag_message[4][128];
    char diag_source[4][32];
    char diag_data[4][32];
    int messages;
    bool message_is_error;
    char message_log[4][512];
    int progresses;
    char progress_title[64];
    char progress_message[96];
    i32 progress_percentage; // -2 once nothing is in progress
    char progress_ended[64]; // the title of the work last told of as ended
    // Answers.
    int answers;
    Status answer_status;
    isize location_count;
    LspLocation locations[4];
    char location_uri[4][512];
    char answer_error[128];
    Arena *keep; // where completions are copied to
    isize completion_count;
    bool incomplete;
    LspCompletionItem completions[8];
    isize range_count;
    LspRange ranges[4];
    isize edit_count;
    LspEdit edit;
    char edit_text[64];
    isize action_count;
    LspCodeAction actions[8]; // their text copied to `keep`
} Seen;

// Too big for the stack, and one test runs at a time.
static Seen seen;

static void keep(char *to, usize cap, Str from) {
    usize n = (usize)from.len < cap - 1 ? (usize)from.len : cap - 1;
    if (n > 0) memcpy(to, from.ptr, n);
    to[n] = 0;
}

static void on_state(void *user, LspClient *c) {
    Seen *s = user;
    if (s->states < (int)ARRAY_COUNT(s->state_log)) s->state_log[s->states] = c->state;
    s->states++;
    loop_stop(s->loop);
}

static void on_diagnostics(void *user, LspClient *c, Str uri, i64 version,
                           const LspDiagnostic *items, isize count) {
    Seen *s = user;
    isize i;
    (void)c;
    (void)version;
    keep(s->diag_uri, sizeof s->diag_uri, uri);
    s->diag_count = count;
    for (i = 0; i < count && i < 4; i++) {
        s->diag[i] = items[i];
        keep(s->diag_message[i], sizeof s->diag_message[i], items[i].message);
        keep(s->diag_source[i], sizeof s->diag_source[i], items[i].source);
        keep(s->diag_data[i], sizeof s->diag_data[i], items[i].data);
    }
    s->diagnostics++;
    loop_stop(s->loop);
}

static void on_message(void *user, LspClient *c, bool is_error, Str text) {
    Seen *s = user;
    (void)c;
    if (s->messages < 4) keep(s->message_log[s->messages], sizeof s->message_log[0], text);
    s->message_is_error = is_error;
    s->messages++;
    loop_stop(s->loop);
}

static void on_progress(void *user, LspClient *c) {
    Seen *s = user;
    const LspProgress *p = lsp_client_progress(c);
    keep(s->progress_title, sizeof s->progress_title, p ? str_from_cstr(p->title) : (Str){0});
    keep(s->progress_message, sizeof s->progress_message,
         p ? str_from_cstr(p->message) : (Str){0});
    s->progress_percentage = p ? p->percentage : -2;
    if (c->progress_ended.active) {
        keep(s->progress_ended, sizeof s->progress_ended, str_from_cstr(c->progress_ended.title));
    }
    s->progresses++;
    loop_stop(s->loop);
}

static void on_locations(void *user, Status st, const LspLocation *items, isize count, Str error) {
    Seen *s = user;
    isize i;
    s->answer_status = st;
    s->location_count = count;
    for (i = 0; i < count && i < 4; i++) {
        s->locations[i] = items[i];
        keep(s->location_uri[i], sizeof s->location_uri[i], items[i].uri);
    }
    keep(s->answer_error, sizeof s->answer_error, error);
    s->answers++;
    if (s->loop) loop_stop(s->loop);
}

static void on_completions(void *user, Status st, const LspCompletionItem *items, isize count,
                           bool incomplete, Str error) {
    Seen *s = user;
    isize i;
    s->answer_status = st;
    s->completion_count = count;
    s->incomplete = incomplete;
    for (i = 0; i < count && i < 8; i++) {
        CHECK(lsp_completion_item_copy(s->keep, &items[i], &s->completions[i]) == CX_OK);
    }
    keep(s->answer_error, sizeof s->answer_error, error);
    s->answers++;
    if (s->loop) loop_stop(s->loop);
}

static void on_ranges(void *user, Status st, const LspRange *items, isize count, Str error) {
    Seen *s = user;
    isize i;
    s->answer_status = st;
    s->range_count = count;
    for (i = 0; i < count && i < 4; i++) s->ranges[i] = items[i];
    keep(s->answer_error, sizeof s->answer_error, error);
    s->answers++;
    if (s->loop) loop_stop(s->loop);
}

static void on_code_actions(void *user, Status st, const LspCodeAction *items, isize count,
                            Str error) {
    Seen *s = user;
    isize i;
    s->answer_status = st;
    s->action_count = count;
    for (i = 0; i < count && i < 8; i++) {
        s->actions[i] = items[i];
        CHECK(str_copy(s->keep, items[i].title, &s->actions[i].title) == CX_OK);
        CHECK(str_copy(s->keep, items[i].json, &s->actions[i].json) == CX_OK);
    }
    keep(s->answer_error, sizeof s->answer_error, error);
    s->answers++;
    if (s->loop) loop_stop(s->loop);
}

// Keeps the first edit only.
static void on_edits(void *user, Status st, const LspEdit *items, isize count, Str error) {
    Seen *s = user;
    s->answer_status = st;
    s->edit_count = count;
    if (count > 0) {
        s->edit = items[0];
        keep(s->edit_text, sizeof s->edit_text, items[0].text);
    }
    keep(s->answer_error, sizeof s->answer_error, error);
    s->answers++;
    if (s->loop) loop_stop(s->loop);
}

static void on_done(void *user, Status st, Str error) {
    Seen *s = user;
    s->answer_status = st;
    keep(s->answer_error, sizeof s->answer_error, error);
    s->answers++;
    if (s->loop) loop_stop(s->loop);
}

// Asks where the thing at `at` is defined.
static Status define(LspClient *c, Str uri, LspPosition at, Seen *s) {
    return lsp_locations(c, LSP_LOCATION_DEFINITION, uri, at, on_locations, s);
}

// Runs the loop until `*counter` has reached `want`. False if it never did.
static bool await(Seen *s, const int *counter, int want) {
    TestTimeout limit;
    if (!test_timeout_start(&limit, s->loop, PATIENCE_MS)) return false;
    while (*counter < want && !limit.expired) {
        if (loop_run(s->loop) != CX_OK) break;
    }
    test_timeout_cancel(&limit);
    return *counter >= want;
}

static bool contains(const char *text, const char *part) {
    return strstr(text, part) != NULL;
}

// Starts the stand-in in the manner given, with these settings and a time
// limit, and waits until its state has changed once: to ready, or to failed.
static bool start_with(LspClient *c, Seen *s, Loop *loop, Str root, const char *manner,
                       Str settings, u64 limit_ms) {
    Str command[2];
    LspEvents events = {s, on_state, on_diagnostics, on_message, on_progress, NULL, NULL, NULL,
                        NULL, NULL};
    Err err = {0};
    *s = (Seen){0};
    s->loop = loop;
    command[0] = SERVER;
    command[1] = str_from_cstr(manner);
    if (lsp_client_start(c, loop, command, 2, root, settings, limit_ms, &events, &err) != CX_OK) {
        fprintf(stderr, "  %s\n", err.msg);
        return false;
    }
    if (c->state != LSP_STARTING) return false;
    return await(s, &s->states, 1);
}

static bool start(LspClient *c, Seen *s, Loop *loop, Str root, const char *manner, u64 limit_ms) {
    return start_with(c, s, loop, root, manner, (Str){0}, limit_ms);
}

void test_client(void) {
    static LspClient c;
    Arena a, loop_arena, nodes;
    RopePool pool;
    Rope text;
    Loop *loop = NULL;
    Err err = {0};
    Str root, uri, file;
    Seen *s = &seen;

    CHECK(arena_init(&a, MB(8)) == CX_OK);
    CHECK(arena_init(&loop_arena, MB(8)) == CX_OK);
    CHECK(arena_init(&nodes, MB(4)) == CX_OK);
    rope_pool_init(&pool, &nodes);
    CHECK(rope_from_str(&pool, S("int a;\nint b;\n"), &text) == CX_OK);
    CHECK(loop_create(&loop_arena, &loop, &err) == CX_OK);
    CHECK(os_cwd(&a, &root) == CX_OK);
    {
        StrBuf path;
        strbuf_init(&path, &a);
        CHECK(strbuf_append(&path, root) == CX_OK);
        CHECK(strbuf_append_byte(&path, (u8)CX_DIR_SEP) == CX_OK);
        CHECK(strbuf_append(&path, S("a file.c")) == CX_OK);
        file = strbuf_str(&path);
    }
    CHECK(lsp_uri_from_path(&a, file, &uri) == CX_OK);
    memset(&c, 0, sizeof c);

    // --- A whole conversation with a server that behaves --------------------------
    {
        Str command[2] = {SERVER, S_INIT("good")};
        LspEvents events = {s, on_state, on_diagnostics, on_message, on_progress, NULL, NULL, NULL,
                        NULL, NULL};
        LspChange change = {{{2, 3}, {2, 4}}, S_INIT("x\ny\tz")};

        *s = (Seen){0};
        s->loop = loop;
        CHECK(lsp_client_start(&c, loop, command, 2, root, (Str){0}, LIMIT_MS, &events, &err) ==
              CX_OK);
        CHECK(c.state == LSP_STARTING && contains(c.name, "test_lsp_server"));
        // Not greeted yet: nothing may be said.
        CHECK(lsp_did_open(&c, uri, S("c"), 1, text) == CX_ERR_BUSY);
        CHECK(define(&c, uri, (LspPosition){0, 0}, s) == CX_ERR_BUSY);
        CHECK(lsp_client_start(&c, loop, command, 2, root, (Str){0}, LIMIT_MS, &events, &err) ==
              CX_ERR_BUSY);

        CHECK(await(s, &s->states, 1) && c.state == LSP_READY && s->state_log[0] == LSP_READY);
        CHECK(c.encoding == LSP_ENCODING_UTF8 && c.sync_incremental && !c.sync_none);
        CHECK(c.can_locate[LSP_LOCATION_DEFINITION] && lsp_client_pending(&c) == 0);

        // Opening a document: the server says what is wrong with it.
        CHECK(lsp_did_open(&c, uri, S("c"), 1, text) == CX_OK);
        CHECK(await(s, &s->diagnostics, 1));
        CHECK(str_eq(str_from_cstr(s->diag_uri), uri));
        CHECK(s->diag_count == 2); // the one with no range is not one
        CHECK(s->diag[0].severity == LSP_WARNING && strcmp(s->diag_message[0], "opened as c") == 0);
        CHECK(strcmp(s->diag_source[0], "stand-in") == 0);
        CHECK(s->diag[0].range.start.line == 1 && s->diag[0].range.start.character == 2);
        CHECK(s->diag[0].range.end.line == 1 && s->diag[0].range.end.character == 5);
        // No severity given is an error; escapes in JSON are read.
        CHECK(s->diag[1].severity == LSP_ERROR && s->diag_source[1][0] == 0);
        CHECK(strcmp(s->diag_message[1], "caf\xC3\xA9 \"q\"") == 0);
        // What a diagnostic carries to be sent back: its data as JSON, and
        // whether its code was a number.
        CHECK(strcmp(s->diag_data[0], "{\"fix\":[1,\"x\"]}") == 0 && s->diag_data[1][0] == 0);
        CHECK(!s->diag[0].code_number && s->diag[1].code_number);

        // A change, with text that has to be escaped on its way.
        CHECK(lsp_did_change(&c, uri, 2, &change, 1) == CX_OK);
        CHECK(await(s, &s->diagnostics, 2) && s->diag_count == 1);
        CHECK(strcmp(s->diag_message[0], "v2 change [x\ny\tz]") == 0);
        CHECK(s->diag[0].range.start.line == 2 && s->diag[0].range.start.character == 3);
        // A pure deletion carries a NULL/0 Str and must still send "text":""
        // so servers do not reject the change event.
        {
            LspChange del = {{{1, 0}, {1, 4}}, {0}};
            CHECK(lsp_did_change(&c, uri, 3, &del, 1) == CX_OK);
            CHECK(await(s, &s->diagnostics, 3) && s->diag_count == 1);
            CHECK(strcmp(s->diag_message[0], "v3 change []") == 0);
            CHECK(s->diag[0].range.start.line == 1 && s->diag[0].range.start.character == 0);
        }
        CHECK(lsp_did_change(&c, uri, 4, &change, 0) == CX_OK); // no changes: nothing sent
        // An empty document whole-text change must also send "text":"".
        CHECK(lsp_did_change_whole(&c, uri, 5, rope_empty(&pool)) == CX_OK);
        CHECK(await(s, &s->diagnostics, 4));
        CHECK(strcmp(s->diag_message[0], "v5 whole []") == 0);
        CHECK(lsp_did_change_whole(&c, uri, 6, text) == CX_OK);
        CHECK(await(s, &s->diagnostics, 5));
        CHECK(strcmp(s->diag_message[0], "v6 whole [int a;\nint b;\n]") == 0);

        // It asked to hear of saves, with the text.
        CHECK(c.save && c.save_text);
        CHECK(lsp_did_save(&c, uri, text) == CX_OK);
        CHECK(await(s, &s->messages, 1) && s->message_is_error);
        CHECK(strcmp(s->message_log[0], "saved badly [int a;\nint b;\n]") == 0);

        // Questions. Nowhere; one place; several.
        CHECK(define(&c, uri, (LspPosition){0, 2}, s) == CX_OK);
        CHECK(lsp_client_pending(&c) == 1);
        CHECK(await(s, &s->answers, 1) && s->answer_status == CX_OK && s->location_count == 0);
        CHECK(lsp_client_pending(&c) == 0);
        CHECK(define(&c, uri, (LspPosition){1, 4}, s) == CX_OK);
        CHECK(await(s, &s->answers, 2) && s->answer_status == CX_OK && s->location_count == 1);
        CHECK(
            str_eq(str_from_cstr(s->location_uri[0]), uri));
        CHECK(s->locations[0].range.start.line == 7 && s->locations[0].range.start.character == 4);
        CHECK(s->locations[0].range.end.character == 9);
        // Two asked at once are each answered.
        CHECK(define(&c, uri, (LspPosition){5, 0}, s) == CX_OK);
        CHECK(define(&c, uri, (LspPosition){6, 0}, s) == CX_OK);
        CHECK(lsp_client_pending(&c) == 2);
        CHECK(await(s, &s->answers, 4) && s->location_count == 2);
        CHECK(s->locations[0].range.start.line == 12 && s->locations[1].range.start.line == 3);
        CHECK(strcmp(s->location_uri[1], "file:///other.c") == 0);
        CHECK(lsp_client_pending(&c) == 0);
        // The other questions about places, each by its own name: the
        // stand-in answers each with a line of its own.
        CHECK(c.can_locate[LSP_LOCATION_DECLARATION] && c.can_locate[LSP_LOCATION_REFERENCES]);
        CHECK(c.can_locate[LSP_LOCATION_TYPE_DEFINITION] &&
              c.can_locate[LSP_LOCATION_IMPLEMENTATION]);
        CHECK(lsp_locations(&c, LSP_LOCATION_DECLARATION, uri, (LspPosition){5, 1}, on_locations,
                            s) == CX_OK);
        CHECK(await(s, &s->answers, 5) && s->location_count == 1);
        CHECK(s->locations[0].range.start.line == 2 && s->locations[0].range.start.character == 1);
        CHECK(lsp_locations(&c, LSP_LOCATION_TYPE_DEFINITION, uri, (LspPosition){5, 1},
                            on_locations, s) == CX_OK);
        CHECK(await(s, &s->answers, 6) && s->locations[0].range.start.line == 3);
        CHECK(lsp_locations(&c, LSP_LOCATION_IMPLEMENTATION, uri, (LspPosition){5, 1},
                            on_locations, s) == CX_OK);
        CHECK(await(s, &s->answers, 7) && s->locations[0].range.start.line == 4);
        // Uses, the declaration among them: asked for, so the fourth is there.
        CHECK(lsp_locations(&c, LSP_LOCATION_REFERENCES, uri, (LspPosition){5, 1}, on_locations,
                            s) == CX_OK);
        CHECK(await(s, &s->answers, 8) && s->location_count == 4);
        CHECK(s->locations[2].range.start.line == 2 && s->locations[3].range.start.line == 3);

        CHECK(lsp_did_close(&c, uri) == CX_OK);
        CHECK(await(s, &s->diagnostics, 6) && s->diag_count == 0);

        // Goodbye, the polite way: the server ends itself.
        lsp_client_stop(&c);
        CHECK(c.state == LSP_STOPPING && s->state_log[1] == LSP_STOPPING);
        CHECK(lsp_did_save(&c, uri, text) == CX_ERR_BUSY);
        CHECK(await(s, &s->states, 3) && c.state == LSP_STOPPED);
        CHECK(c.failure[0] == 0);
        lsp_client_stop(&c); // nothing to stop
        CHECK(s->states == 3);
        CHECK(loop_run(loop) == CX_OK && process_live_count(loop) == 0);
        CHECK(loop_live_timers(loop) == 0);
        lsp_client_destroy(&c);
    }

    // --- An older server: UTF-16, whole texts, no definitions, no saves ---------------
    CHECK(start(&c, s, loop, root, "utf16", LIMIT_MS) && c.state == LSP_READY);
    CHECK(c.encoding == LSP_ENCODING_UTF16 && !c.sync_incremental && !c.sync_none);
    CHECK(!c.can_locate[LSP_LOCATION_DEFINITION]);
    CHECK(define(&c, uri, (LspPosition){1, 1}, s) == CX_ERR_UNSUPPORTED);
    CHECK(lsp_document_highlight(&c, uri, (LspPosition){1, 1}, on_ranges, s) ==
          CX_ERR_UNSUPPORTED);
    {
        LspRange stretch = {{0, 0}, {1, 0}};
        CHECK(lsp_format(&c, uri, &stretch, 4, true, 0, on_edits, s) == CX_ERR_UNSUPPORTED);
    }
    CHECK(lsp_code_actions(&c, uri, (LspRange){{0, 0}, {0, 1}}, NULL, 0, on_code_actions, s) ==
          CX_ERR_UNSUPPORTED);
    {
        LspChange change = {{{0, 0}, {0, 0}}, S_INIT("x")};
        CHECK(lsp_did_change(&c, uri, 2, &change, 1) == CX_ERR_UNSUPPORTED);
    }
    // Not told of the save: the next it hears is the change.
    CHECK(!c.save && lsp_did_save(&c, uri, text) == CX_OK);
    CHECK(lsp_did_change_whole(&c, uri, 2, text) == CX_OK);
    CHECK(await(s, &s->diagnostics, 1) && contains(s->diag_message[0], "v2 whole"));
    CHECK(s->messages == 0);
    // Dropped while running: ended, and nothing more is heard.
    lsp_client_destroy(&c);
    CHECK(c.state == LSP_STOPPED && s->states == 1 && s->answers == 0);
    CHECK(loop_run(loop) == CX_OK && process_live_count(loop) == 0);

    // --- Servers that go wrong while being greeted -----------------------------------
    CHECK(start(&c, s, loop, root, "refuse", LIMIT_MS) && c.state == LSP_FAILED);
    CHECK(contains(c.failure, "refused to start") && contains(c.failure, "no licence"));
    CHECK(lsp_did_open(&c, uri, S("c"), 1, text) == CX_ERR_BUSY);
    lsp_client_stop(&c); // nothing runs: nothing happens
    CHECK(c.state == LSP_FAILED);
    lsp_client_destroy(&c);
    CHECK(loop_run(loop) == CX_OK && process_live_count(loop) == 0);

    CHECK(start(&c, s, loop, root, "crash", LIMIT_MS) && c.state == LSP_FAILED);
    // Its exit code, and the last thing it said.
    CHECK(contains(c.failure, "exit code 3") && contains(c.failure, ": I cannot go on"));
    CHECK(!contains(c.failure, "first line"));
    lsp_client_destroy(&c);

    CHECK(start(&c, s, loop, root, "garbage", LIMIT_MS) && c.state == LSP_FAILED);
    CHECK(contains(c.failure, "not a message"));
    lsp_client_destroy(&c);
    CHECK(start(&c, s, loop, root, "badjson", LIMIT_MS) && c.state == LSP_FAILED);
    CHECK(contains(c.failure, "not a message") && s->states == 1);
    lsp_client_destroy(&c);
    CHECK(loop_run(loop) == CX_OK && process_live_count(loop) == 0);

    // Not greeted back in time: said, and ended.
    CHECK(start(&c, s, loop, root, "mute", 50) && c.state == LSP_FAILED);
    CHECK(contains(c.failure, "did not answer the greeting in time"));
    CHECK(c.process == NULL && lsp_client_pending(&c) == 0);
    lsp_client_destroy(&c);
    CHECK(loop_run(loop) == CX_OK && process_live_count(loop) == 0);

    // --- Questions that are not answered with places -----------------------------------
    // A server that never answers: whoever asked is told when the client goes.
    CHECK(start(&c, s, loop, root, "silent", LIMIT_MS) && c.state == LSP_READY);
    CHECK(define(&c, uri, (LspPosition){3, 0}, s) == CX_OK);
    CHECK(define(&c, uri, (LspPosition){4, 0}, s) == CX_OK);
    s->loop = NULL; // the answers come at once, not from the loop
    lsp_client_destroy(&c);
    CHECK(s->answers == 2 && s->answer_status == CX_ERR_CANCELLED && s->location_count == 0);
    CHECK(loop_run(loop) == CX_OK && process_live_count(loop) == 0);
    // Or, if it does not go, when the time is up: the server is told it
    // need not answer (the stand-in answers that with an error, too late
    // to matter, and says so).
    CHECK(start(&c, s, loop, root, "silent", SHORT_LIMIT_MS) && c.state == LSP_READY);
    CHECK(define(&c, uri, (LspPosition){3, 0}, s) == CX_OK);
    CHECK(await(s, &s->answers, 1) && s->answer_status == CX_ERR_TIMEOUT);
    CHECK(lsp_client_pending(&c) == 0 && c.timer == NULL);
    CHECK(await(s, &s->messages, 1) && strcmp(s->message_log[0], "cancelled 2") == 0);
    CHECK(c.state == LSP_READY && s->answers == 1);
    // Asked to stop: what is waiting is called off at once; and when it
    // does not end in time, it is ended.
    CHECK(define(&c, uri, (LspPosition){3, 0}, s) == CX_OK);
    lsp_client_stop(&c);
    CHECK(s->answers == 2 && s->answer_status == CX_ERR_CANCELLED && c.state == LSP_STOPPING);
    CHECK(await(s, &s->states, 3) && c.state == LSP_STOPPED && lsp_client_pending(&c) == 0);
    lsp_client_destroy(&c);
    // More questions than can be kept track of.
    CHECK(start(&c, s, loop, root, "silent", LIMIT_MS) && c.state == LSP_READY);
    {
        int i;
        for (i = 0; i < LSP_PENDING_MAX; i++) {
            CHECK(define(&c, uri, (LspPosition){3, 0}, s) == CX_OK);
        }
        CHECK(define(&c, uri, (LspPosition){3, 0}, s) == CX_ERR_BUSY);
        CHECK(lsp_client_pending(&c) == LSP_PENDING_MAX && s->answers == 0);
        s->loop = NULL;
        lsp_client_destroy(&c);
        CHECK(s->answers == LSP_PENDING_MAX);
    }
    CHECK(loop_run(loop) == CX_OK && process_live_count(loop) == 0);

    // The server's own error, in its own words.
    CHECK(start(&c, s, loop, root, "error", LIMIT_MS) && c.state == LSP_READY);
    CHECK(define(&c, uri, (LspPosition){3, 0}, s) == CX_OK);
    CHECK(await(s, &s->answers, 1) && s->answer_status == CX_ERR_IO && s->location_count == 0);
    CHECK(strcmp(s->answer_error, "index not built") == 0);
    lsp_client_destroy(&c);

    // Places said the other way (LocationLink); what is no place is passed over.
    CHECK(start(&c, s, loop, root, "link", LIMIT_MS) && c.state == LSP_READY);
    CHECK(c.can_locate[LSP_LOCATION_DEFINITION]);
    CHECK(define(&c, uri, (LspPosition){3, 6}, s) == CX_OK);
    CHECK(await(s, &s->answers, 1) && s->answer_status == CX_OK && s->location_count == 1);
    CHECK(contains(s->location_uri[0], "a%20file.c.h"));
    CHECK(s->locations[0].range.start.line == 13 && s->locations[0].range.start.character == 6);
    CHECK(s->locations[0].range.end.character == 9);
    // It wants to hear of saves, but not the text.
    CHECK(c.save && !c.save_text && lsp_did_save(&c, uri, text) == CX_OK);
    CHECK(await(s, &s->messages, 1) && strcmp(s->message_log[0], "saved badly") == 0);
    lsp_client_destroy(&c);
    CHECK(loop_run(loop) == CX_OK && process_live_count(loop) == 0);

    // --- Where a thing is named; formatting a stretch ---------------------------------
    // Highlights without a range are passed over; the stretch is sent as asked.
    CHECK(start(&c, s, loop, root, "formatfast", LIMIT_MS) && c.state == LSP_READY);
    CHECK(c.can_highlight && c.can_format_range);
    CHECK(lsp_document_highlight(&c, uri, (LspPosition){1, 4}, on_ranges, s) == CX_OK);
    CHECK(await(s, &s->answers, 1) && s->answer_status == CX_OK && s->range_count == 3);
    CHECK(s->ranges[1].start.line == 1 && s->ranges[1].start.character == 4);
    CHECK(s->ranges[2].end.line == 2 && s->ranges[2].end.character == 5);
    {
        LspRange stretch = {{2, 1}, {3, 0}};
        CHECK(lsp_format(&c, uri, &stretch, 4, true, 0, on_edits, s) == CX_OK);
        CHECK(await(s, &s->answers, 2) && s->answer_status == CX_OK && s->edit_count == 1);
        CHECK(strcmp(s->edit_text, "[2:1-3:0]") == 0);
        CHECK(s->edit.range.start.character == 1 && s->edit.range.end.line == 3);
    }
    lsp_client_destroy(&c);
    CHECK(loop_run(loop) == CX_OK && process_live_count(loop) == 0);

    // --- Completions -------------------------------------------------------------------
    // One item of each kind the stand-in has, in the order it sent them: what
    // goes in, and in place of what.
    CHECK(start(&c, s, loop, root, "complete", SHORT_LIMIT_MS) && c.state == LSP_READY);
    s->keep = &a;
    // What asks when typed, of one character or of two.
    CHECK(c.can_complete && c.can_resolve && c.trigger_count == 2);
    CHECK(strcmp(c.triggers[0], ".") == 0 && strcmp(c.triggers[1], "->") == 0);
    CHECK(lsp_completion(&c, uri, (LspPosition){2, 3}, (Str){0}, on_completions, s) == CX_OK);
    CHECK(await(s, &s->answers, 1) && s->answer_status == CX_OK && s->completion_count == 6);
    {
        const LspCompletionItem *items = s->completions;
        CHECK(!s->incomplete && str_eq(items[0].text, S("alpha")) && !items[0].has_range);
        CHECK(str_eq(items[0].sort, S("2")) && str_eq(items[0].filter, S("alpha")));
        CHECK(items[0].data.len > 0 && !items[0].snippet && items[0].extra_count == 0);
        CHECK(str_eq(items[1].label, S("alphabet")) && str_eq(items[1].text, S("alphabet_soup")));
        CHECK(str_eq(items[2].text, S("gamma_ray")) && items[2].has_range);
        CHECK(items[2].range.start.line == 2 && items[2].range.start.character == 0);
        CHECK(items[2].range.end.line == 2 && items[2].range.end.character == 3);
        CHECK(items[2].extra_count == 1 && str_eq(items[2].extra[0].text, S("#include <gamma>\n")));
        // Of an edit that may insert or replace, the range for inserting.
        CHECK(items[3].has_range && items[3].range.end.character == 3);
        CHECK(items[4].snippet && str_eq(items[4].text, S("snip(${1:first},\n$2)$0")));
        CHECK(str_eq(items[5].detail, S("int docs")) && items[5].markdown);
        CHECK(str_eq(items[5].documentation, S("```c\nint docs;\n```")));
    }
    // Asked by typing one of its characters: a list that typing on asks again for.
    CHECK(lsp_completion(&c, uri, (LspPosition){2, 3}, S("->"), on_completions, s) == CX_OK);
    CHECK(await(s, &s->answers, 2) && s->completion_count == 1 && s->incomplete);
    CHECK(str_eq(s->completions[0].label, S("member2")));
    // More of an item, asked with the item as it came (copied, as the
    // answer's memory is the client's).
    CHECK(lsp_completion(&c, uri, (LspPosition){2, 3}, (Str){0}, on_completions, s) == CX_OK);
    CHECK(await(s, &s->answers, 3) && s->completion_count == 6);
    CHECK(lsp_completion_resolve(&c, s->completions[0].data, on_completions, s) == CX_OK);
    CHECK(await(s, &s->answers, 4) && s->answer_status == CX_OK && s->completion_count == 1);
    CHECK(str_eq(s->completions[0].documentation, S("resolved alpha")));
    // Not answered in time: the asker is told. Given up on: nobody is, and
    // the server is told it need not answer, as it is in time.
    CHECK(lsp_completion(&c, uri, (LspPosition){9, 0}, (Str){0}, on_completions, s) == CX_OK);
    CHECK(await(s, &s->answers, 5) && s->answer_status == CX_ERR_TIMEOUT);
    CHECK(lsp_completion(&c, uri, (LspPosition){9, 0}, (Str){0}, on_completions, s) == CX_OK);
    lsp_cancel(&c, s);
    CHECK(lsp_client_pending(&c) == 0 && c.timer == NULL);
    CHECK(await(s, &s->messages, 2) && contains(s->message_log[1], "cancelled"));
    CHECK(s->answers == 5);
    lsp_client_destroy(&c);
    CHECK(loop_run(loop) == CX_OK && process_live_count(loop) == 0);

    // --- Code actions --------------------------------------------------------------
    // Asked with a diagnostic, which goes as it came: its code a number, its
    // data verbatim (the stand-in says it back). Of the actions, the one with
    // no title is left out; the rest say what they carry.
    CHECK(start(&c, s, loop, root, "actions", SHORT_LIMIT_MS) && c.state == LSP_READY);
    CHECK(c.can_code_action && c.can_resolve_code_action);
    s->keep = &a;
    {
        LspDiagnostic sent = {.range = {{0, 4}, {0, 5}},
                              .severity = LSP_HINT,
                              .message = S_INIT("m"),
                              .code = S_INIT("7"),
                              .code_number = true,
                              .data = S_INIT("{\"k\":[1]}")};
        LspWorkspaceEdit edit;
        Str why = {0};
        CHECK(lsp_code_actions(&c, uri, (LspRange){{0, 0}, {1, 0}}, &sent, 1, on_code_actions, s) ==
              CX_OK);
        CHECK(await(s, &s->answers, 1) && s->answer_status == CX_OK && s->action_count == 4);
        CHECK(strcmp(s->message_log[0],
                     "diagnostic {'severity':4,'code':7,'message':'m','data':{'k':[1]}}") == 0);
        CHECK(str_eq(s->actions[0].title, S("Make it long")) && s->actions[0].has_edit);
        CHECK(!s->actions[0].has_command && !s->actions[0].disabled);
        CHECK(s->actions[1].has_command && !s->actions[1].has_edit);
        CHECK(!s->actions[2].has_command && !s->actions[2].has_edit && s->actions[3].disabled);
        // An action's edits, read when wanted.
        CHECK(lsp_code_action_edit(&a, s->actions[0].json, &edit, &why) == CX_OK);
        CHECK(edit.count == 1 && edit.documents[0].count == 1);
        CHECK(str_eq(edit.documents[0].edits[0].text, S("long")));
        // More of one, asked with the action as it came: now it has edits.
        CHECK(lsp_code_action_resolve(&c, s->actions[2].json, on_code_actions, s) == CX_OK);
        CHECK(await(s, &s->answers, 2) && s->answer_status == CX_OK && s->action_count == 1);
        CHECK(s->actions[0].has_edit && str_eq(s->actions[0].title, S("Resolve me")));
        // A command run: the server asks for edits (refused here, with no
        // editor to make them) and then answers.
        CHECK(lsp_code_actions(&c, uri, (LspRange){{0, 0}, {1, 0}}, NULL, 0, on_code_actions, s) ==
              CX_OK);
        CHECK(await(s, &s->answers, 3) && s->action_count == 4);
        CHECK(lsp_execute_command(&c, s->actions[1].json, on_done, s) == CX_OK);
        CHECK(await(s, &s->answers, 4) && s->answer_status == CX_OK && lsp_client_pending(&c) == 0);
        // A command by name, only if the server lists it, with arguments that
        // are an array.
        CHECK(lsp_workspace_command(&c, S("celix.nothing"), (Str){0}, on_done, s) ==
              CX_ERR_UNSUPPORTED);
        CHECK(lsp_workspace_command(&c, S("celix.run"), S("{}"), on_done, s) == CX_ERR_INVALID_ARG);
        CHECK(lsp_workspace_command(&c, S("celix.run"), S("[1,\"a\"]"), on_done, s) == CX_OK);
        CHECK(await(s, &s->answers, 5) && s->answer_status == CX_OK && lsp_client_pending(&c) == 0);
        // Not answered in time: the asker is told.
        CHECK(lsp_code_actions(&c, uri, (LspRange){{8, 0}, {8, 1}}, NULL, 0, on_code_actions, s) ==
              CX_OK);
        CHECK(await(s, &s->answers, 6) && s->answer_status == CX_ERR_TIMEOUT);
    }
    lsp_client_destroy(&c);
    CHECK(loop_run(loop) == CX_OK && process_live_count(loop) == 0);

    // --- A server that asks things of the editor ---------------------------------------
    // Each is answered: settings with "none" for each asked about, a
    // registration with agreement, the workspace folders with the root,
    // edits, with no editor to make them, as not made; anything else with a
    // refusal. (The stand-in says each answer back, quotes as apostrophes.)
    CHECK(start(&c, s, loop, root, "ask", LIMIT_MS) && c.state == LSP_READY);
    CHECK(await(s, &s->messages, 4) && !s->message_is_error);
    CHECK(contains(s->message_log[0], "'id':900,'result':[null,null]"));
    CHECK(contains(s->message_log[1], "'id':'reg-1','result':null"));
    CHECK(contains(s->message_log[2], "'id':902,'result':{'applied':false,'failureReason':"));
    {
        StrBuf want;
        strbuf_init(&want, &a);
        CHECK(strbuf_append(&want, S("'id':903,'result':[{'uri':'")) == CX_OK);
        CHECK(strbuf_append(&want, c.root_uri) == CX_OK);
        CHECK(strbuf_append(&want, S("','name':'")) == CX_OK);
        CHECK(strbuf_append_byte(&want, 0) == CX_OK);
        CHECK(contains(s->message_log[3], (const char *)strbuf_str(&want).ptr));
    }
    CHECK(c.state == LSP_READY);
    lsp_client_destroy(&c);
    CHECK(loop_run(loop) == CX_OK && process_live_count(loop) == 0);

    // --- Settings ----------------------------------------------------------------------
    // Given at the start as the initialisation options, and for each section
    // asked about: a key, a path of keys, none there (null), a list, and no
    // section at all (everything).
    CHECK(start_with(&c, s, loop, root, "settings",
                     S("{\"alpha\":{\"beta\":1,\"name\":\"x\"},\"list\":[1,true]}"), LIMIT_MS) &&
          c.state == LSP_READY);
    CHECK(await(s, &s->messages, 2));
    CHECK(strcmp(s->message_log[0],
                 "options {'alpha':{'beta':1,'name':'x'},'list':[1,true]}") == 0);
    CHECK(contains(s->message_log[1],
                   "'result':[1,null,[1,true],{'alpha':{'beta':1,'name':'x'},'list':[1,true]}]"));
    lsp_client_destroy(&c);
    CHECK(loop_run(loop) == CX_OK && process_live_count(loop) == 0);

    // --- Progress and log --------------------------------------------------------------
    // Work begun and reported on, as the status line shows it; ended when the
    // server hears of a save. What it logs and writes to its error stream is
    // kept in the order it comes. The server may have begun by the time the
    // client is seen to be ready: nothing is in progress until it has.
    CHECK(start(&c, s, loop, root, "progress", LIMIT_MS) && c.state == LSP_READY);
    CHECK(lsp_client_progress(&c) == NULL || s->progresses > 0);
    CHECK(await(s, &s->progresses, 2));
    CHECK(strcmp(s->progress_title, "indexing") == 0 && s->progress_percentage == 42);
    CHECK(strcmp(s->progress_message, "3/7") == 0 && s->progress_ended[0] == 0);
    CHECK(lsp_did_save(&c, uri, text) == CX_OK);
    CHECK(await(s, &s->progresses, 3) && s->progress_percentage == -2);
    CHECK(strcmp(s->progress_ended, "indexing") == 0 && !c.progress_ended.active);
    CHECK(lsp_client_progress(&c) == NULL);
    {
        Str log;
        char *logged;
        CHECK(byte_ring_read(&c.log, &a, &log) == CX_OK && str_to_cstr(&a, log, &logged) == CX_OK &&
              contains(logged, "indexed 3 files\n") && contains(logged, "cache is cold"));
    }
    lsp_client_destroy(&c);
    CHECK(loop_run(loop) == CX_OK && process_live_count(loop) == 0);

    // --- Nothing to start -------------------------------------------------------------
    {
        Str missing[1] = {S_INIT("celix-no-such-language-server")};
        LspEvents events = {s, on_state, on_diagnostics, on_message, on_progress, NULL, NULL, NULL,
                        NULL, NULL};
        *s = (Seen){0};
        s->loop = loop;
        err = (Err){0};
        CHECK(lsp_client_start(&c, loop, missing, 1, root, (Str){0}, LIMIT_MS, &events, &err) ==
              CX_ERR_NOT_FOUND);
        CHECK(contains(err.msg, "celix-no-such-language-server") &&
              contains(err.msg, "not installed"));
        CHECK(c.state == LSP_STOPPED && c.process == NULL && s->states == 0);
        CHECK(lsp_client_start(&c, loop, missing, 0, root, (Str){0}, LIMIT_MS, &events, &err) ==
              CX_ERR_INVALID_ARG);
        // A root that is no full path cannot be told to a server.
        missing[0] = SERVER;
        CHECK(lsp_client_start(&c, loop, missing, 1, S("relative"), (Str){0}, LIMIT_MS, &events,
                               &err) ==
              CX_ERR_INVALID_ARG);
        // Settings that are not a JSON object cannot be given to a server.
        CHECK(lsp_client_start(&c, loop, missing, 1, root, S("[1]"), LIMIT_MS, &events, &err) ==
              CX_ERR_INVALID_ARG);
        CHECK(lsp_client_start(&c, loop, missing, 1, root, S("{oops"), LIMIT_MS, &events, &err) ==
              CX_ERR_INVALID_ARG);
        CHECK(c.state == LSP_STOPPED && process_live_count(loop) == 0);
    }
    lsp_client_destroy(&c); // harmless on one that is not running
    lsp_client_destroy(&c);

    loop_destroy(loop);
    rope_release(&text);
    rope_pool_destroy(&pool);
    arena_destroy(&nodes);
    arena_destroy(&loop_arena);
    arena_destroy(&a);
}
