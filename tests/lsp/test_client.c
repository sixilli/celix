#include "lsp/client.h"

#include "core/str.h"
#include "lsp/uri.h"
#include "platform/os.h"

#include "test.h"

// The stand-in server (tests/lsp_server.c), and how long to wait for it
// before deciding it will never do what is waited for.
#define SERVER S(TEST_LSP_SERVER_PATH)
#define PATIENCE_MS 20000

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
    int messages;
    bool message_is_error;
    char message_log[4][512];
    // Answers.
    int answers;
    Status answer_status;
    isize location_count;
    LspLocation locations[4];
    char location_uri[4][512];
    char answer_error[128];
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

static void on_diagnostics(void *user, LspClient *c, Str uri, const LspDiagnostic *items,
                           isize count) {
    Seen *s = user;
    isize i;
    (void)c;
    keep(s->diag_uri, sizeof s->diag_uri, uri);
    s->diag_count = count;
    for (i = 0; i < count && i < 4; i++) {
        s->diag[i] = items[i];
        keep(s->diag_message[i], sizeof s->diag_message[i], items[i].message);
        keep(s->diag_source[i], sizeof s->diag_source[i], items[i].source);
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

// Starts the stand-in in the manner given and waits until its state has
// changed once: to ready, or to failed.
static bool start(LspClient *c, Seen *s, Loop *loop, Str root, const char *manner) {
    Str command[2];
    LspEvents events = {s, on_state, on_diagnostics, on_message};
    Err err = {0};
    *s = (Seen){0};
    s->loop = loop;
    command[0] = SERVER;
    command[1] = str_from_cstr(manner);
    if (lsp_client_start(c, loop, command, 2, root, &events, &err) != CX_OK) {
        fprintf(stderr, "  %s\n", err.msg);
        return false;
    }
    if (c->state != LSP_STARTING) return false;
    return await(s, &s->states, 1);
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
        LspEvents events = {s, on_state, on_diagnostics, on_message};
        LspChange change = {{{2, 3}, {2, 4}}, S_INIT("x\ny\tz")};

        *s = (Seen){0};
        s->loop = loop;
        CHECK(lsp_client_start(&c, loop, command, 2, root, &events, &err) == CX_OK);
        CHECK(c.state == LSP_STARTING && contains(c.name, "test_lsp_server"));
        // Not greeted yet: nothing may be said.
        CHECK(lsp_did_open(&c, uri, S("c"), 1, text) == CX_ERR_BUSY);
        CHECK(define(&c, uri, (LspPosition){0, 0}, s) == CX_ERR_BUSY);
        CHECK(lsp_client_start(&c, loop, command, 2, root, &events, &err) == CX_ERR_BUSY);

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

        // A change, with text that has to be escaped on its way.
        CHECK(lsp_did_change(&c, uri, 2, &change, 1) == CX_OK);
        CHECK(await(s, &s->diagnostics, 2) && s->diag_count == 1);
        CHECK(strcmp(s->diag_message[0], "v2 change [x\ny\tz]") == 0);
        CHECK(s->diag[0].range.start.line == 2 && s->diag[0].range.start.character == 3);
        CHECK(lsp_did_change(&c, uri, 3, &change, 0) == CX_OK); // no changes: nothing sent
        CHECK(lsp_did_change_whole(&c, uri, 4, text) == CX_OK);
        CHECK(await(s, &s->diagnostics, 3));
        CHECK(strcmp(s->diag_message[0], "v4 whole [int a;\nint b;\n]") == 0);

        CHECK(lsp_did_save(&c, uri) == CX_OK);
        CHECK(await(s, &s->messages, 1) && s->message_is_error);
        CHECK(strcmp(s->message_log[0], "saved badly") == 0);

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
        CHECK(await(s, &s->diagnostics, 4) && s->diag_count == 0);

        // Goodbye, the polite way: the server ends itself.
        lsp_client_stop(&c);
        CHECK(c.state == LSP_STOPPING && s->state_log[1] == LSP_STOPPING);
        CHECK(lsp_did_save(&c, uri) == CX_ERR_BUSY);
        CHECK(await(s, &s->states, 3) && c.state == LSP_STOPPED);
        CHECK(c.failure[0] == 0);
        lsp_client_stop(&c); // nothing to stop
        CHECK(s->states == 3);
        CHECK(loop_run(loop) == CX_OK && process_live_count(loop) == 0);
        lsp_client_destroy(&c);
    }

    // --- An older server: UTF-16, whole texts, no definitions ------------------------
    CHECK(start(&c, s, loop, root, "utf16") && c.state == LSP_READY);
    CHECK(c.encoding == LSP_ENCODING_UTF16 && !c.sync_incremental && !c.sync_none);
    CHECK(!c.can_locate[LSP_LOCATION_DEFINITION]);
    CHECK(define(&c, uri, (LspPosition){1, 1}, s) == CX_ERR_UNSUPPORTED);
    {
        LspChange change = {{{0, 0}, {0, 0}}, S_INIT("x")};
        CHECK(lsp_did_change(&c, uri, 2, &change, 1) == CX_ERR_UNSUPPORTED);
    }
    CHECK(lsp_did_change_whole(&c, uri, 2, text) == CX_OK);
    CHECK(await(s, &s->diagnostics, 1) && contains(s->diag_message[0], "v2 whole"));
    // Dropped while running: ended, and nothing more is heard.
    lsp_client_destroy(&c);
    CHECK(c.state == LSP_STOPPED && s->states == 1 && s->answers == 0);
    CHECK(loop_run(loop) == CX_OK && process_live_count(loop) == 0);

    // --- Servers that go wrong while being greeted -----------------------------------
    CHECK(start(&c, s, loop, root, "refuse") && c.state == LSP_FAILED);
    CHECK(contains(c.failure, "refused to start") && contains(c.failure, "no licence"));
    CHECK(lsp_did_open(&c, uri, S("c"), 1, text) == CX_ERR_BUSY);
    lsp_client_stop(&c); // nothing runs: nothing happens
    CHECK(c.state == LSP_FAILED);
    lsp_client_destroy(&c);
    CHECK(loop_run(loop) == CX_OK && process_live_count(loop) == 0);

    CHECK(start(&c, s, loop, root, "crash") && c.state == LSP_FAILED);
    // Its exit code, and the last thing it said.
    CHECK(contains(c.failure, "exit code 3") && contains(c.failure, ": I cannot go on"));
    CHECK(!contains(c.failure, "first line"));
    lsp_client_destroy(&c);

    CHECK(start(&c, s, loop, root, "garbage") && c.state == LSP_FAILED);
    CHECK(contains(c.failure, "not a message"));
    lsp_client_destroy(&c);
    CHECK(start(&c, s, loop, root, "badjson") && c.state == LSP_FAILED);
    CHECK(contains(c.failure, "not a message") && s->states == 1);
    lsp_client_destroy(&c);
    CHECK(loop_run(loop) == CX_OK && process_live_count(loop) == 0);

    // --- Questions that are not answered with places -----------------------------------
    // A server that never answers: whoever asked is told when the client goes.
    CHECK(start(&c, s, loop, root, "silent") && c.state == LSP_READY);
    CHECK(define(&c, uri, (LspPosition){3, 0}, s) == CX_OK);
    CHECK(define(&c, uri, (LspPosition){4, 0}, s) == CX_OK);
    s->loop = NULL; // the answers come at once, not from the loop
    lsp_client_destroy(&c);
    CHECK(s->answers == 2 && s->answer_status == CX_ERR_CANCELLED && s->location_count == 0);
    CHECK(loop_run(loop) == CX_OK && process_live_count(loop) == 0);
    // The same when it is asked to stop.
    CHECK(start(&c, s, loop, root, "silent") && c.state == LSP_READY);
    CHECK(define(&c, uri, (LspPosition){3, 0}, s) == CX_OK);
    lsp_client_stop(&c);
    CHECK(s->answers == 1 && s->answer_status == CX_ERR_CANCELLED && c.state == LSP_STOPPING);
    CHECK(await(s, &s->states, 3) && c.state == LSP_STOPPED);
    lsp_client_destroy(&c);
    // More questions than can be kept track of.
    CHECK(start(&c, s, loop, root, "silent") && c.state == LSP_READY);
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
    CHECK(start(&c, s, loop, root, "error") && c.state == LSP_READY);
    CHECK(define(&c, uri, (LspPosition){3, 0}, s) == CX_OK);
    CHECK(await(s, &s->answers, 1) && s->answer_status == CX_ERR_IO && s->location_count == 0);
    CHECK(strcmp(s->answer_error, "index not built") == 0);
    lsp_client_destroy(&c);

    // Places said the other way (LocationLink); what is no place is passed over.
    CHECK(start(&c, s, loop, root, "link") && c.state == LSP_READY);
    CHECK(c.can_locate[LSP_LOCATION_DEFINITION]);
    CHECK(define(&c, uri, (LspPosition){3, 6}, s) == CX_OK);
    CHECK(await(s, &s->answers, 1) && s->answer_status == CX_OK && s->location_count == 1);
    CHECK(contains(s->location_uri[0], "a%20file.c.h"));
    CHECK(s->locations[0].range.start.line == 13 && s->locations[0].range.start.character == 6);
    CHECK(s->locations[0].range.end.character == 9);
    lsp_client_destroy(&c);
    CHECK(loop_run(loop) == CX_OK && process_live_count(loop) == 0);

    // --- A server that asks things of the editor ---------------------------------------
    // Each is answered: settings with "none" for each asked about, a
    // registration with agreement, anything else with a refusal. (The
    // stand-in says each answer back, quotes as apostrophes.)
    CHECK(start(&c, s, loop, root, "ask") && c.state == LSP_READY);
    CHECK(await(s, &s->messages, 3) && !s->message_is_error);
    CHECK(contains(s->message_log[0], "'id':900,'result':[null,null]"));
    CHECK(contains(s->message_log[1], "'id':'reg-1','result':null"));
    CHECK(contains(s->message_log[2], "'id':902,'error':{'code':-32601"));
    CHECK(c.state == LSP_READY);
    lsp_client_destroy(&c);
    CHECK(loop_run(loop) == CX_OK && process_live_count(loop) == 0);

    // --- Nothing to start -------------------------------------------------------------
    {
        Str missing[1] = {S_INIT("celix-no-such-language-server")};
        LspEvents events = {s, on_state, on_diagnostics, on_message};
        *s = (Seen){0};
        s->loop = loop;
        err = (Err){0};
        CHECK(lsp_client_start(&c, loop, missing, 1, root, &events, &err) == CX_ERR_NOT_FOUND);
        CHECK(contains(err.msg, "celix-no-such-language-server") &&
              contains(err.msg, "not installed"));
        CHECK(c.state == LSP_STOPPED && c.process == NULL && s->states == 0);
        CHECK(lsp_client_start(&c, loop, missing, 0, root, &events, &err) == CX_ERR_INVALID_ARG);
        // A root that is no full path cannot be told to a server.
        missing[0] = SERVER;
        CHECK(lsp_client_start(&c, loop, missing, 1, S("relative"), &events, &err) ==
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
