#include "editor/language_servers.h"

#include <stdio.h>

#include "core/markdown.h"
#include "core/path.h"
#include "core/snippet.h"
#include "core/sort.h"
#include "core/str.h"
#include "core/strbuf.h"
#include "core/text.h"
#include "core/textobject.h"
#include "editor/command.h"
#include "editor/cursor.h"
#include "editor/editor.h"
#include "editor/workspace.h"
#include "lsp/uri.h"
#include "platform/file.h"
#include "platform/os.h"

// More separate changes than this since the server was last told, and it
// is sent the whole text instead: one message, however many places.
#define CHANGES_MAX 256

// How much of a line is shown beside a place in a picker, in bytes.
#define PLACE_TEXT_MAX 300

// How far back from the cursor the opening bracket of a call is looked for,
// in bytes; and how long signature help is waited for, which is asked while
// typing and is of no use late.
#define SIGNATURE_SCAN_MAX 4096
#define SIGNATURE_TIMEOUT_MS 3000

// A server that crashes is started again after RESTART_DELAY_MS, four
// times as long for each crash in a row (LANGUAGE_SERVERS_RESTARTS_MAX in
// a row at most). A run longer than RESTART_STABLE_MS ends a row.
#define RESTART_DELAY_MS 500
#define RESTART_STABLE_MS 60000

// How long quitting waits for the servers to end.
#define QUIT_WAIT_MS 500

// What each question about places is called, by LspLocationKind: the
// picker's title, and the thing asked for, in the message line.
static const struct {
    const char *title;
    const char *thing;
} PLACES[LSP_LOCATION_KIND_COUNT] = {
    {"Definitions", "definition"},
    {"Declarations", "declaration"},
    {"Type definitions", "type definition"},
    {"Implementations", "implementation"},
    {"References", "reference"},
};

// --- Finding things --------------------------------------------------------------

// The buffer whose document the server calls `uri` and has open, or NULL.
// Compared as files, not as text: a server may spell a drive or an escape
// otherwise than the editor does ("file:///c%3A/src" for "file:///C:/src"),
// or reach the file through a link. A file that is not there yet is compared
// as a normalised path.
static Buffer *buffer_for_uri(Editor *ed, const LanguageServer *s, Str uri) {
    ArenaMark mark = arena_mark(ed->scratch);
    Buffer *found = NULL;
    Str path, want, rest;
    isize i;
    if (lsp_uri_to_path(ed->scratch, uri, &path) != CX_OK ||
        path_normalize(ed->scratch, path, &want) != CX_OK) {
        arena_rewind(mark);
        return NULL;
    }
    for (i = 0; i < ed->buffer_count && !found; i++) {
        Buffer *b = ed->buffers[i];
        ArenaMark each = arena_mark(ed->scratch);
        Str full, plain;
        if (b->server.server == s && b->server.opened == s->generation &&
            ((os_full_path(ed->scratch, b->doc.path, &full) == CX_OK &&
              path_normalize(ed->scratch, full, &plain) == CX_OK &&
              path_relative(plain, want, &rest) && str_eq(rest, S("."))) ||
             file_same(ed->scratch, b->doc.path, path))) {
            found = b;
        }
        arena_rewind(each);
    }
    arena_rewind(mark);
    return found;
}

// The language of a buffer's document: the one chosen for it, or the one its
// name and first line suggest. Known as soon as the file is loaded, whether
// or not it has been shown.
static Language *buffer_language(Editor *ed, Buffer *b) {
    if (ed->languages.runtime_dir_count == 0) return NULL;
    return b->doc.language_chosen ? b->doc.language_chosen
                                  : document_detect_language(&b->doc, &ed->languages);
}

// The program's name, for messages: what languages.toml says, without
// its directory.
static Str server_name(const Language *language) {
    return language->server_count > 0 ? path_base(language->server[0]) : S("language server");
}

// The byte offset in the document as it now is of a place the server gave
// in the text as it knows it.
static isize offset_now(const Document *d, LspPosition p, LspEncoding encoding, Assoc assoc) {
    bool mapped = d->has_untold && !d->untold_lost;
    Rope known = mapped ? d->untold_base : d->text;
    isize at = lsp_position_offset(known, p, encoding);
    if (mapped) at = changeset_map_pos(&d->untold, at, assoc);
    return at > d->text.len ? d->text.len : at;
}

// --- Events from the servers -----------------------------------------------------

static void on_restart(void *user);

static void on_state(void *user, LspClient *c) {
    LanguageServer *s = user;
    Editor *ed = s->ed;
    if (ed->language_servers.quitting) return;
    if (c->state == LSP_READY) s->was_ready = true;
    if (c->state == LSP_FAILED && s->was_ready) {
        // A crash: it is started again, later each time it crashes soon
        // after it was started.
        if (loop_now_ms(ed->loop) - s->started_ms >= RESTART_STABLE_MS) s->restarts = 0;
        if (s->restarts < LANGUAGE_SERVERS_RESTARTS_MAX &&
            loop_timer_start(ed->loop, (u64)RESTART_DELAY_MS << (2 * s->restarts), 0, on_restart, s,
                             &s->restart_timer, NULL) == CX_OK) {
            s->restarts++;
            editor_message(ed, true, "%s; starting it again", c->failure);
        } else {
            editor_message(ed, true, "%s; :lsp-restart starts it again", c->failure);
        }
    } else if (c->state == LSP_FAILED) {
        editor_message(ed, true, "%s", c->failure);
    } else if (c->state == LSP_READY && ed->message[0] == 0) {
        // Said only if nothing else is: that it is ready is the usual case.
        editor_message(ed, false, "%s is ready", c->name);
    }
    // Documents are opened, or their diagnostics dropped, at the next frame.
    editor_wake(ed);
}

static DiagnosticSeverity severity_from(LspSeverity severity) {
    switch (severity) {
    case LSP_ERROR: return DIAGNOSTIC_ERROR;
    case LSP_WARNING: return DIAGNOSTIC_WARNING;
    case LSP_INFORMATION: return DIAGNOSTIC_INFO;
    case LSP_HINT: return DIAGNOSTIC_HINT;
    }
    return DIAGNOSTIC_ERROR;
}

// A report is acted on if it is for a document that is open in the server
// and not for a version older than the last it was sent: by then the text
// has moved on, and the places in it are wrong. A diagnostic's message has
// the server's code for it after, in brackets.
static void on_diagnostics(void *user, LspClient *c, Str uri, i64 version,
                           const LspDiagnostic *items, isize count) {
    LanguageServer *s = user;
    Editor *ed = s->ed;
    ArenaMark mark = arena_mark(ed->scratch);
    Buffer *b = buffer_for_uri(ed, s, uri);
    Diagnostic *list = NULL;
    isize i;
    bool ready = false;

    if (!b || (version != LSP_VERSION_UNKNOWN && version < b->server.version)) {
        arena_rewind(mark);
        return;
    }
    list = ARENA_ARRAY(ed->scratch, Diagnostic, count > 0 ? count : 1);
    for (i = 0; list && i < count; i++) {
        StrBuf text;
        list[i].from = offset_now(&b->doc, items[i].range.start, c->encoding, ASSOC_AFTER);
        list[i].to = offset_now(&b->doc, items[i].range.end, c->encoding, ASSOC_BEFORE);
        list[i].severity = severity_from(items[i].severity);
        list[i].source = items[i].source;
        list[i].tags = (u8)((items[i].unnecessary ? DIAGNOSTIC_TAG_UNNECESSARY : 0) |
                            (items[i].deprecated ? DIAGNOSTIC_TAG_DEPRECATED : 0));
        list[i].said = items[i].message;
        list[i].code = items[i].code;
        list[i].code_number = items[i].code_number;
        list[i].data = items[i].data;
        strbuf_init(&text, ed->scratch);
        if (strbuf_append(&text, items[i].message) != CX_OK ||
            (items[i].code.len > 0 &&
             strbuf_appendf(&text, " [%.*s]", (int)items[i].code.len,
                            (const char *)items[i].code.ptr) != CX_OK)) {
            list = NULL;
        } else {
            list[i].message = strbuf_str(&text);
        }
    }
    ready = list && diagnostics_set(&b->doc.diagnostics, list, count, b->doc.text.len) == CX_OK;
    // Out of memory for them: none is better than a wrong list.
    if (!ready) diagnostics_clear(&b->doc.diagnostics);
    arena_rewind(mark);
    editor_wake(ed);
}

static void on_server_message(void *user, LspClient *c, bool is_error, Str text) {
    LanguageServer *s = user;
    editor_message(s->ed, is_error, "%s: %.*s", c->name, (int)text.len, (const char *)text.ptr);
    editor_wake(s->ed);
}

static void on_progress(void *user, LspClient *c) {
    LanguageServer *s = user;
    (void)c;
    editor_wake(s->ed);
}

static Status apply_workspace_edit(Editor *ed, const LanguageServer *s, Status st,
                                   const LspWorkspaceEdit *edit, Str error, const char *what,
                                   Err *err);

static Status on_apply_edit(void *user, LspClient *c, Status st, const LspWorkspaceEdit *edit,
                            Str error, Err *err) {
    LanguageServer *s = user;
    editor_wake(s->ed);
    return apply_workspace_edit(s->ed, s, st, edit, error, c->name, err);
}

// --- Starting --------------------------------------------------------------------

// Starts the server of `s`. If it cannot be, says so in the message line:
// a program that is not installed as a note, and only the first time for its
// language unless `asked`, as when the person has asked for it to be tried
// again; any other failure as an error.
static Status start(Editor *ed, LanguageServer *s, bool asked) {
    LanguageServers *all = &ed->language_servers;
    LspEvents events = {s, on_state, on_diagnostics, on_server_message, on_progress, on_apply_edit};
    Err err = {0};
    Status st;
    u64 timeout_s = s->language->server_timeout_s > 0 ? (u64)s->language->server_timeout_s
                                                      : (u64)ed->language_server_timeout_s;
    s->generation++;
    s->start_failed = false;
    s->was_ready = false;
    s->started_ms = loop_now_ms(ed->loop);
    st = lsp_client_start(&s->client, ed->loop, s->language->server, s->language->server_count,
                          s->root, s->language->config, timeout_s * 1000U, &events, &err);
    if (st != CX_OK) {
        bool said = false;
        isize i;
        s->start_failed = true;
        for (i = 0; i < all->missing_said_count; i++) {
            if (all->missing_said[i] == s->language) said = true;
        }
        if (st == CX_ERR_NOT_FOUND && said && !asked) return st;
        if (st == CX_ERR_NOT_FOUND && !said && all->missing_said_count < LANGUAGE_SERVERS_MAX) {
            all->missing_said[all->missing_said_count++] = s->language;
        }
        editor_message_at(ed, st == CX_ERR_NOT_FOUND ? MESSAGE_WARNING : MESSAGE_ERROR, "%s",
                          err.msg[0] ? err.msg : status_name(st));
    }
    return st;
}

// Calls off a start after a crash that is waiting to happen.
static void cancel_restart(LanguageServer *s) {
    if (s->restart_timer) loop_timer_cancel(s->restart_timer);
    s->restart_timer = NULL;
}

// The wait after a crash is over: the server is started again, and its
// documents are opened in it when it is ready.
static void on_restart(void *user) {
    LanguageServer *s = user;
    Status ignored;
    cancel_restart(s);
    ignored = start(s->ed, s, false); // a failure to start has been said
    (void)ignored;
    editor_wake(s->ed);
}

// The server for `language` in the workspace `root`: the one there is, or
// one started now. NULL if there is none and none can be started. With
// every place taken, one whose server could not be started is given up: the
// files that had it are left without a server until :lsp-restart.
static LanguageServer *server_for(Editor *ed, Language *language, Str root) {
    LanguageServers *all = &ed->language_servers;
    LanguageServer *free_slot = NULL, *given_up = NULL;
    Status st;
    isize i;
    for (i = 0; i < LANGUAGE_SERVERS_MAX; i++) {
        LanguageServer *s = &all->items[i];
        if (!s->language) {
            if (!free_slot) free_slot = s;
            continue;
        }
        if (s->language == language && str_eq(s->root, root) && !s->retiring) return s;
        if (s->start_failed && !given_up) given_up = s;
    }
    if (!free_slot && given_up) {
        for (i = 0; i < ed->buffer_count; i++) {
            BufferServer *bs = &ed->buffers[i]->server;
            if (bs->server == given_up) bs->server = NULL;
        }
        cancel_restart(given_up);
        lsp_client_destroy(&given_up->client);
        free_slot = given_up;
    }
    if (!free_slot) {
        if (!all->full_said) {
            editor_message(ed, true, "No room for another language server: %d are running",
                           LANGUAGE_SERVERS_MAX);
            all->full_said = true;
        }
        return NULL;
    }
    st = free_slot->arena.base ? CX_OK : arena_init(&free_slot->arena, KB(64));
    if (st == CX_OK) {
        arena_reset(&free_slot->arena);
        st = str_copy(&free_slot->arena, root, &free_slot->root);
    }
    if (st != CX_OK) {
        if (!all->memory_said) {
            editor_message(ed, true, "Out of memory: no language server can be started");
            all->memory_said = true;
        }
        return NULL;
    }
    free_slot->ed = ed;
    free_slot->language = language;
    // A failure to start is kept in the slot, so that it is not tried at
    // every frame; it has been said.
    if (start(ed, free_slot, false) != CX_OK) free_slot->start_failed = true;
    return free_slot;
}

// Works out which server a buffer belongs with, when its language is new.
static void find_server(Editor *ed, Buffer *b) {
    BufferServer *bs = &b->server;
    Language *language = buffer_language(ed, b);
    ArenaMark mark = arena_mark(ed->scratch);
    Str full, root;

    bs->language = language;
    bs->server = NULL;
    bs->opened = 0;
    if (!language || language->server_count == 0 || b->doc.path.len == 0) return;
    if (os_full_path(ed->scratch, b->doc.path, &full) == CX_OK &&
        workspace_root(ed->scratch, ed->scratch, path_dir(full), &root) == CX_OK) {
        bs->server = server_for(ed, language, root);
    }
    arena_rewind(mark);
}

// --- Telling ---------------------------------------------------------------------

// Tells the server of the changes made to the document since it was last
// told: as changes if it takes them and there are not too many, otherwise
// the whole text.
static Status send_changes(Editor *ed, Buffer *b, Str uri) {
    Document *d = &b->doc;
    LspClient *c = &b->server.server->client;
    ArenaMark mark = arena_mark(ed->scratch);
    bool whole = !c->sync_incremental || d->untold_lost;
    TextEdit *edits = NULL;
    isize count = 0, i;
    Status st;

    if (!d->has_untold) return CX_OK;
    // The changes as replacements in the text the server knows, front to back.
    if (!whole) {
        const ChangeSet *cs = &d->untold;
        isize at = 0;
        edits = ARENA_ARRAY(ed->scratch, TextEdit, CHANGES_MAX);
        if (!edits) whole = true;
        for (i = 0; i < cs->len && !whole; i++) {
            const ChangeOp *op = &cs->items[i];
            bool joins = count > 0 && edits[count - 1].to == at;
            if (op->kind == CHANGE_RETAIN) {
                at += op->len;
                continue;
            }
            if (!joins) {
                if (count == CHANGES_MAX) {
                    whole = true;
                    break;
                }
                edits[count++] = (TextEdit){at, at, {0}};
            }
            if (op->kind == CHANGE_DELETE) {
                edits[count - 1].to += op->len;
                at += op->len;
            } else if (edits[count - 1].text.len == 0) {
                edits[count - 1].text = (Str){op->text, op->len};
            } else {
                // Two inserts side by side (a change set may keep them so).
                Str joined;
                if (str_concat(ed->scratch, edits[count - 1].text, (Str){op->text, op->len},
                               &joined) != CX_OK) {
                    whole = true;
                    break;
                }
                edits[count - 1].text = joined;
            }
        }
    }
    b->server.version++;
    if (whole) {
        st = lsp_did_change_whole(c, uri, b->server.version, d->text);
    } else {
        // Back to front, so that each is where the server will find it: a
        // change further on has not yet moved the text before it.
        LspChange *changes = ARENA_ARRAY(ed->scratch, LspChange, count > 0 ? count : 1);
        if (!changes) {
            arena_rewind(mark);
            return CX_ERR_OOM;
        }
        for (i = 0; i < count; i++) {
            const TextEdit *e = &edits[count - 1 - i];
            changes[i].range.start = lsp_position_at(d->untold_base, e->from, c->encoding);
            changes[i].range.end = lsp_position_at(d->untold_base, e->to, c->encoding);
            changes[i].text = e->text;
        }
        st = lsp_did_change(c, uri, b->server.version, changes, count);
    }
    arena_rewind(mark);
    // If it could not be told, the server has gone, which is found out
    // and said elsewhere; what was untold stays untold until then.
    if (st != CX_OK) return st;
    return document_track_changes(d);
}

// Brings one buffer and its server into step.
static void sync_buffer(Editor *ed, Buffer *b) {
    BufferServer *bs = &b->server;
    Document *d = &b->doc;
    LanguageServer *s;
    ArenaMark mark;
    Str uri;

    if (bs->language != buffer_language(ed, b)) {
        // A new language, or a first one: whatever it was open in is not
        // its server any more.
        language_servers_closing(ed, b);
        document_untrack_changes(d);
        diagnostics_clear(&d->diagnostics);
        find_server(ed, b);
    }
    s = bs->server;
    if (!s) return;
    if (s->client.state != LSP_READY) {
        // Gone, or not there yet: what it said no longer holds, and the
        // document will be opened afresh when it is back.
        if (bs->opened) {
            bs->opened = 0;
            document_untrack_changes(d);
            diagnostics_clear(&d->diagnostics);
        }
        return;
    }
    mark = arena_mark(ed->scratch);
    if (document_uri(d, ed->scratch, &uri) != CX_OK) {
        arena_rewind(mark);
        return;
    }
    if (bs->opened != s->generation) {
        bs->version = 1;
        if (lsp_did_open(&s->client, uri, s->language->id, bs->version, d->text) == CX_OK &&
            document_track_changes(d) == CX_OK) {
            bs->opened = s->generation;
        }
    } else {
        Status ignored = send_changes(ed, b, uri); // see send_changes
        (void)ignored;
    }
    arena_rewind(mark);
}

static void follow_symbol_picker(Editor *ed);

void language_servers_sync(Editor *ed) {
    LanguageServers *all = &ed->language_servers;
    bool used[LANGUAGE_SERVERS_MAX] = {false};
    isize i;
    if (!ed->loop || !ed->use_language_servers) return;
    follow_symbol_picker(ed);
    for (i = 0; i < ed->buffer_count; i++) {
        const LanguageServer *s;
        sync_buffer(ed, ed->buffers[i]);
        s = ed->buffers[i]->server.server;
        if (s) used[s - all->items] = true;
    }
    // A server no file is left for is asked to end, and its place is free
    // once it has; one that never ran has nothing to wait for.
    for (i = 0; i < LANGUAGE_SERVERS_MAX; i++) {
        LanguageServer *s = &all->items[i];
        if (!s->language || used[i]) continue;
        if (s->client.state == LSP_READY || s->client.state == LSP_STARTING) {
            s->retiring = true;
            lsp_client_stop(&s->client);
        }
        if (s->client.state == LSP_STOPPED || s->client.state == LSP_FAILED) {
            cancel_restart(s);
            lsp_client_destroy(&s->client);
            s->language = NULL;
            s->start_failed = false;
            s->retiring = false;
        }
    }
}

void language_servers_saved(Editor *ed, Buffer *b) {
    ArenaMark mark = arena_mark(ed->scratch);
    LanguageServer *s = b->server.server;
    Str uri;
    b->server.settled = false;
    if (!s || b->server.opened != s->generation || s->client.state != LSP_READY) return;
    if (document_uri(&b->doc, ed->scratch, &uri) == CX_OK) {
        // The server must know the text before it hears it was saved.
        Status ignored = send_changes(ed, b, uri);
        if (ignored == CX_OK) ignored = lsp_did_save(&s->client, uri, b->doc.text);
        (void)ignored; // a server gone is found out elsewhere
    }
    arena_rewind(mark);
}

void language_servers_closing(Editor *ed, Buffer *b) {
    ArenaMark mark = arena_mark(ed->scratch);
    LanguageServer *s = b->server.server;
    Str uri;
    if (s && b->server.opened == s->generation && s->client.state == LSP_READY &&
        document_uri(&b->doc, ed->scratch, &uri) == CX_OK) {
        Status ignored = lsp_did_close(&s->client, uri); // a server gone is no matter
        (void)ignored;
    }
    b->server = (BufferServer){0};
    arena_rewind(mark);
}

// Marks the end of the wait for servers to end on quitting.
static void on_quit_limit(void *user) {
    bool *expired = user;
    *expired = true;
}

void language_servers_quit(Editor *ed) {
    LanguageServers *all = &ed->language_servers;
    LoopTimer *limit = NULL;
    bool expired = false, waiting = false;
    isize i;
    all->quitting = true;
    for (i = 0; i < LANGUAGE_SERVERS_MAX; i++) {
        LanguageServer *s = &all->items[i];
        cancel_restart(s);
        lsp_client_stop(&s->client);
        waiting = waiting || s->client.state == LSP_STOPPING;
    }
    // If no timer can keep the limit, nothing is waited for.
    if (!waiting || loop_timer_start(ed->loop, QUIT_WAIT_MS, 0, on_quit_limit, &expired, &limit,
                                     NULL) != CX_OK) {
        return;
    }
    while (waiting && !expired) {
        loop_turn(ed->loop);
        waiting = false;
        for (i = 0; i < LANGUAGE_SERVERS_MAX; i++) {
            waiting = waiting || all->items[i].client.state == LSP_STOPPING;
        }
    }
    loop_timer_cancel(limit);
}

void language_servers_destroy(Editor *ed) {
    LanguageServers *all = &ed->language_servers;
    isize i;
    // Questions still waiting are answered as cancelled: none is to be acted on.
    all->quitting = true;
    for (i = 0; i < LANGUAGE_SERVERS_MAX; i++) {
        LanguageServer *s = &all->items[i];
        cancel_restart(s);
        lsp_client_destroy(&s->client);
        if (s->arena.base) arena_destroy(&s->arena);
    }
    if (all->places_arena.base) arena_destroy(&all->places_arena);
    if (all->save_arena.base) arena_destroy(&all->save_arena);
    rope_release(&all->completions.asked.text);
    if (all->completions.arena.base) arena_destroy(&all->completions.arena);
    if (all->format_arena.base) arena_destroy(&all->format_arena);
    if (all->code_actions.arena.base) arena_destroy(&all->code_actions.arena);
    *all = (LanguageServers){0};
}

// --- Commands ----------------------------------------------------------------------

// The server of the document being edited, or NULL, having said why.
static LanguageServer *current_server(Editor *ed, bool must_be_ready) {
    Language *language = ed->doc->syntax.language;
    LanguageServer *s = ed->buffer->server.server;
    Str name;
    if (!ed->loop || !ed->use_language_servers) {
        editor_message(ed, true, "Language servers are not available here");
        return NULL;
    }
    if (!language || language->server_count == 0) {
        editor_message(ed, true, "No language server is set for %s",
                       language ? language->name : "this file");
        return NULL;
    }
    if (!s) {
        if (ed->buffer->doc.path.len > 0) {
            editor_message(ed, true, "No language server is running for this file: :lsp-restart");
        } else {
            editor_message(ed, true, "%s has no file name for a language server to know it by",
                           language->name);
        }
        return NULL;
    }
    if (!must_be_ready) return s;
    name = server_name(language);
    switch (s->client.state) {
    case LSP_READY: return s;
    case LSP_STARTING:
        editor_message(ed, false, "%.*s is starting", (int)name.len, (const char *)name.ptr);
        break;
    case LSP_STOPPING:
    case LSP_STOPPED:
        editor_message(ed, true, "%.*s is not running: :lsp-restart starts it", (int)name.len,
                       (const char *)name.ptr);
        break;
    case LSP_FAILED: editor_message(ed, true, "%s", s->client.failure); break;
    }
    return NULL;
}

Status language_servers_restart(Editor *ed) {
    Buffer *b = ed->buffer;
    LanguageServer *s;
    if (!b->server.server && ed->loop && ed->use_language_servers && b->doc.path.len > 0) {
        // Given up for want of a place: a place is looked for again, and
        // the server then started as any other is.
        find_server(ed, b);
    }
    s = current_server(ed, false);
    if (!s) return CX_OK;
    cancel_restart(s);
    s->restarts = 0;
    lsp_client_destroy(&s->client);
    // Its documents are opened afresh, and their diagnostics dropped, at
    // the next frame: the new run is another generation.
    if (start(ed, s, true) == CX_OK) {
        Str name = server_name(s->language);
        editor_message(ed, false, "Starting %.*s", (int)name.len, (const char *)name.ptr);
    }
    return CX_OK;
}

Status language_servers_stop(Editor *ed) {
    LanguageServer *s = current_server(ed, false);
    Str name;
    if (!s) return CX_OK;
    name = server_name(s->language);
    cancel_restart(s);
    if (s->client.state == LSP_STOPPED || s->client.state == LSP_FAILED || s->start_failed) {
        editor_message(ed, false, "%.*s is not running", (int)name.len, (const char *)name.ptr);
        return CX_OK;
    }
    lsp_client_stop(&s->client);
    editor_message(ed, false, "Stopping %.*s", (int)name.len, (const char *)name.ptr);
    return CX_OK;
}

// Goes to a place a server pointed to.
static Status go_to_place(Editor *ed, const ServerPlace *place) {
    Range where;
    isize at;

    if (editor_go_to_file(ed, place->path) != CX_OK) return CX_OK;
    // If the document is open in its server, the place is in the text the
    // server knows; otherwise it is in the file, which is what was read.
    at = offset_now(ed->doc, place->position, place->encoding, ASSOC_AFTER);
    where = cursor_widen(ed->doc->text, range_point(at));
    return editor_select(ed, &where, 1, 0);
}

static Status accept_place(Editor *ed, const PickerItem *item) {
    LanguageServers *all = &ed->language_servers;
    if (item->data < 0 || item->data >= all->place_count)
        return CX_OK; // a later answer replaced them
    return go_to_place(ed, &all->places[item->data]);
}

// What choosing a symbol of the project does; a function of its own, so that
// the picker holding them is known by it (still_asking, follow_symbol_picker).
static Status accept_workspace_symbol(Editor *ed, const PickerItem *item) {
    return accept_place(ed, item);
}

static Status place_of_item(Editor *ed, const PickerItem *item, PickerPlace *out) {
    LanguageServers *all = &ed->language_servers;
    *out = (PickerPlace){0, {0}, -1};
    if (item->data < 0 || item->data >= all->place_count) return CX_OK;
    out->path = all->places[item->data].path;
    out->line = (isize)all->places[item->data].position.line;
    return CX_OK;
}

// Offers the places in a picker: "path:line:column", relative to the
// directory the editor is working in where they are inside it, and for a
// file that is open, the text of the line after it.
static Status pick_place(Editor *ed, const char *title) {
    LanguageServers *all = &ed->language_servers;
    const Buffer *open = NULL;
    Str cwd = {0};
    StrBuf line;
    u8 text[PLACE_TEXT_MAX];
    isize i, k;
    Status ignored = os_cwd(ed->scratch, &cwd); // without it, paths are shown whole
    (void)ignored;
    TRY(picker_begin(&ed->picker, title, accept_place));
    ed->picker.place = place_of_item;
    strbuf_init(&line, ed->scratch);
    for (i = 0; i < all->place_count; i++) {
        const ServerPlace *place = &all->places[i];
        Str shown = place->path;
        if (cwd.len > 0 && shown.len > cwd.len + 1 &&
            str_starts_with(shown, cwd) && path_is_sep(shown.ptr[cwd.len])) {
            shown = (Str){shown.ptr + cwd.len + 1, shown.len - cwd.len - 1};
        }
        strbuf_clear(&line);
        TRY(strbuf_append(&line, shown));
        TRY(strbuf_appendf(&line, ":%d:%d", (int)place->position.line + 1,
                           (int)place->position.character + 1));
        // Places in one file come together: it is looked for once.
        if (i == 0 || !str_eq(place->path, all->places[i - 1].path)) {
            open = editor_buffer_for_path(ed, place->path);
        }
        if (open) {
            Rope rope = open->doc.text;
            isize at = offset_now(&open->doc, place->position, place->encoding, ASSOC_AFTER);
            isize from = text_line_start(rope, at), to = text_line_end(rope, at);
            Str shown_text;
            // Without its indentation, and cut to a length worth showing.
            while (from < to) {
                u8 c = rope_byte_at(rope, from);
                if (c != ' ' && c != '\t') break;
                from++;
            }
            if (to - from > PLACE_TEXT_MAX) to = text_cluster_start(rope, from + PLACE_TEXT_MAX);
            shown_text = text_slice(rope, from, to, text, (isize)sizeof text);
            TRY(strbuf_append(&line, S(": ")));
            // Tabs and other control characters have no place in a one-line list.
            for (k = 0; k < shown_text.len; k++) {
                TRY(strbuf_append_byte(&line, shown_text.ptr[k] < ' ' ? ' ' : shown_text.ptr[k]));
            }
        }
        TRY(picker_add(&ed->picker, strbuf_str(&line), (i64)i));
    }
    return editor_open_picker(ed, "No places to go to");
}

// The window that asked `q`, if `q` is the question asked last and the window
// is open and shows the buffer it asked about; NULL if not.
static Window *asked_last(Editor *ed, const ServerQuestion *q) {
    Window *asker = editor_window_by_id(ed, q->window);
    if (q->sequence != ed->language_servers.asked || !asker || asker->buffer->id != q->buffer) {
        return NULL;
    }
    return asker;
}

// The window that asked `q`, if its answer is still wanted; NULL if not. An
// answer to a question asked before the last one is not what the user is
// waiting for. Nor is one that comes after they have gone on to something
// else: the window closed or showing another buffer, a change to the text,
// typing, a prompt or a picker. The picker of the project's symbols is the
// one picker that is open on purpose while its answers come.
static Window *still_asking(Editor *ed, const ServerQuestion *q) {
    Window *asker = asked_last(ed, q);
    const Document *d;
    bool symbols = ed->mode == MODE_PICKER && ed->picker.accept == accept_workspace_symbol;
    if (!asker) return NULL;
    d = &asker->buffer->doc;
    if (d->has_pending || d->history.current != q->revision ||
        d->history_drops != q->history_drops ||
        (ed->mode != MODE_NORMAL && ed->mode != MODE_SELECT && !symbols)) {
        return NULL;
    }
    return asker;
}

static void on_places(void *user, Status st, const LspLocation *items, isize count, Str error) {
    ServerQuestion *slot = user;
    ServerQuestion q = *slot;
    Editor *ed = q.ed;
    LanguageServers *all = &ed->language_servers;
    const char *thing = PLACES[q.kind].thing;
    Window *asker, *edited = ed->window;
    ArenaMark mark;
    isize i;
    Status done = CX_OK;

    *slot = (ServerQuestion){0};
    // The client is going away (it was stopped, or the editor is closing):
    // nobody is waiting any more.
    if (st == CX_ERR_CANCELLED) return;
    asker = still_asking(ed, &q);
    if (!asker) return;
    if (st != CX_OK) {
        if (error.len == 0) error = str_from_cstr(status_name(st));
        editor_message(ed, true, "No %s: %.*s", thing, (int)error.len, (const char *)error.ptr);
        editor_wake(ed);
        return;
    }
    mark = arena_mark(ed->scratch);
    // Kept until the next answer: the picker refers to them.
    if (!all->places_arena.base) done = arena_init(&all->places_arena, MB(16));
    if (done == CX_OK) {
        arena_reset(&all->places_arena);
        all->place_count = 0;
        all->places = ARENA_ARRAY(&all->places_arena, ServerPlace, count > 0 ? count : 1);
        if (!all->places) done = CX_ERR_OOM;
    }
    for (i = 0; done == CX_OK && i < count; i++) {
        ServerPlace *place = &all->places[all->place_count];
        // A place that is not a file on this machine is passed over.
        if (lsp_uri_to_path(&all->places_arena, items[i].uri, &place->path) != CX_OK) continue;
        place->position = items[i].range.start;
        place->encoding = q.encoding;
        all->place_count++;
    }
    if (done != CX_OK) {
        all->place_count = 0;
    } else if (all->place_count == 0) {
        editor_message(ed, false, "No %s found", thing);
    } else if (all->place_count == 1) {
        // In the window that asked, which is edited for that only.
        done = editor_focus_window(ed, asker);
        if (done == CX_OK) {
            Status back;
            done = go_to_place(ed, &all->places[0]);
            back = editor_focus_window(ed, edited);
            if (done == CX_OK) done = back;
        }
    } else {
        // The choice is made in the window that asked.
        done = editor_focus_window(ed, asker);
        if (done == CX_OK) done = pick_place(ed, PLACES[q.kind].title);
    }
    if (done != CX_OK) editor_message(ed, true, "Go to %s: %s", thing, status_name(done));
    arena_rewind(mark);
    editor_wake(ed);
}

Status language_servers_goto(Editor *ed, LspLocationKind kind) {
    LanguageServer *s = current_server(ed, true);
    LanguageServers *all = &ed->language_servers;
    ServerQuestion *q = NULL;
    Buffer *b = ed->buffer;
    Range primary = selection_primary(&ed->doc->selection);
    LspPosition position;
    Str uri;
    Status st;
    isize i;

    if (!s) return CX_OK;
    if (b->server.opened != s->generation) {
        editor_message(ed, false, "%s has not been told of this file yet", s->client.name);
        return CX_OK;
    }
    for (i = 0; i < LANGUAGE_SERVERS_QUESTIONS_MAX && !q; i++) {
        if (!all->questions[i].ed) q = &all->questions[i];
    }
    TRY(document_uri(ed->doc, ed->scratch, &uri));
    // The server must know the text the cursor is in.
    TRY(send_changes(ed, b, uri));
    position =
        lsp_position_at(ed->doc->text, cursor_pos(ed->doc->text, primary), s->client.encoding);
    st = q ? lsp_locations(&s->client, kind, uri, position, on_places, q) : CX_ERR_BUSY;
    if (st == CX_ERR_UNSUPPORTED) {
        editor_message(ed, true, "%s cannot find %ss", s->client.name, PLACES[kind].thing);
        return CX_OK;
    }
    if (st == CX_ERR_BUSY) {
        editor_message(ed, true, "%s has too many questions waiting", s->client.name);
        return CX_OK;
    }
    TRY(st);
    *q = (ServerQuestion){ed, kind, s->client.encoding, ++all->asked, ed->window->id, b->id,
                          ed->doc->history.current, ed->doc->history_drops, 0};
    return CX_OK;
}

// Says that the server's answer to a question about symbols was an error.
static void symbols_failed(Editor *ed, Status st, Str error) {
    if (error.len == 0) error = str_from_cstr(status_name(st));
    editor_message(ed, true, "No symbols: %.*s", (int)error.len, (const char *)error.ptr);
    editor_wake(ed);
}

// Makes the list of places that choosing a symbol goes to, and the picker's
// items for them: for `workspace`, replacing the items of the open picker of
// the project's symbols, and otherwise (the symbols of the document at path
// `document`) beginning a picker. Each item is the symbol's kind, its name
// with what holds it, and where: its line, and for the project its file,
// relative to the directory the editor is working in if inside it. A symbol
// in a file that is not on this machine is passed over. The list is kept in
// `places` until the next answer.
static Status add_symbols(Editor *ed, const ServerQuestion *q, const LspSymbol *items, isize count,
                          Str document, bool workspace) {
    LanguageServers *all = &ed->language_servers;
    Str cwd = {0}, here = {0};
    StrBuf line;
    Status ignored = os_cwd(ed->scratch, &cwd); // without it, paths are shown whole
    isize i;
    (void)ignored;

    if (!all->places_arena.base) TRY(arena_init(&all->places_arena, MB(16)));
    arena_reset(&all->places_arena);
    all->place_count = 0;
    all->places = ARENA_ARRAY(&all->places_arena, ServerPlace, count > 0 ? count : 1);
    if (!all->places) return CX_ERR_OOM;
    TRY(str_copy(&all->places_arena, document, &here));
    if (workspace) {
        picker_clear_items(&ed->picker);
    } else {
        TRY(picker_begin(&ed->picker, "Symbols", accept_place));
        ed->picker.place = place_of_item;
    }
    strbuf_init(&line, ed->scratch);
    for (i = 0; i < count; i++) {
        const LspSymbol *symbol = &items[i];
        ServerPlace *place = &all->places[all->place_count];
        Str shown;
        place->path = here;
        if (symbol->uri.len > 0 &&
            lsp_uri_to_path(&all->places_arena, symbol->uri, &place->path) != CX_OK) {
            continue;
        }
        place->position = symbol->range.start;
        place->encoding = q->encoding;
        strbuf_clear(&line);
        TRY(strbuf_appendf(&line, "%-11s %.*s", lsp_symbol_kind_name(symbol->kind),
                           (int)symbol->name.len, (const char *)symbol->name.ptr));
        if (symbol->container.len > 0) {
            TRY(strbuf_appendf(&line, " (%.*s)", (int)symbol->container.len,
                               (const char *)symbol->container.ptr));
        }
        if (workspace) {
            if (!path_relative(place->path, cwd, &shown)) shown = place->path;
            TRY(strbuf_appendf(&line, "  %.*s", (int)shown.len, (const char *)shown.ptr));
        }
        TRY(strbuf_appendf(&line, ":%d", (int)place->position.line + 1));
        TRY(picker_add(&ed->picker, strbuf_str(&line), (i64)all->place_count));
        all->place_count++;
    }
    return CX_OK;
}

static void on_document_symbols(void *user, Status st, const LspSymbol *items, isize count,
                                Str error) {
    ServerQuestion *slot = user;
    ServerQuestion q = *slot;
    Editor *ed = q.ed;
    Window *asker;
    ArenaMark mark;
    Status done;

    *slot = (ServerQuestion){0};
    if (st == CX_ERR_CANCELLED) return; // see on_places
    asker = still_asking(ed, &q);
    if (!asker) return;
    if (st != CX_OK) {
        symbols_failed(ed, st, error);
        return;
    }
    mark = arena_mark(ed->scratch);
    // The choice is made in the window that asked.
    done = editor_focus_window(ed, asker);
    if (done == CX_OK) done = add_symbols(ed, &q, items, count, asker->buffer->doc.path, false);
    if (done == CX_OK) done = editor_open_picker(ed, "No symbols found");
    if (done != CX_OK) editor_message(ed, true, "Symbols: %s", status_name(done));
    arena_rewind(mark);
    editor_wake(ed);
}

Status language_servers_document_symbols(Editor *ed) {
    LanguageServer *s = current_server(ed, true);
    LanguageServers *all = &ed->language_servers;
    ServerQuestion *q = NULL;
    Buffer *b = ed->buffer;
    Str uri;
    Status st;
    isize i;

    if (!s) return CX_OK;
    if (b->server.opened != s->generation) {
        editor_message(ed, false, "%s has not been told of this file yet", s->client.name);
        return CX_OK;
    }
    for (i = 0; i < LANGUAGE_SERVERS_QUESTIONS_MAX && !q; i++) {
        if (!all->questions[i].ed) q = &all->questions[i];
    }
    TRY(document_uri(ed->doc, ed->scratch, &uri));
    TRY(send_changes(ed, b, uri));
    st = q ? lsp_document_symbols(&s->client, uri, on_document_symbols, q) : CX_ERR_BUSY;
    if (st == CX_ERR_UNSUPPORTED) {
        editor_message(ed, true, "%s cannot list symbols", s->client.name);
        return CX_OK;
    }
    if (st == CX_ERR_BUSY) {
        editor_message(ed, true, "%s has too many questions waiting", s->client.name);
        return CX_OK;
    }
    TRY(st);
    *q = (ServerQuestion){ed, 0, s->client.encoding, ++all->asked, ed->window->id, b->id,
                          ed->doc->history.current, ed->doc->history_drops, 0};
    return CX_OK;
}

// The answer to a question about the project's symbols is no more wanted
// (another is to be asked, or the picker has gone): the server is told, and
// the question's place is free.
static void call_off_symbols(LanguageServers *all) {
    if (!all->symbol_waiting) return;
    lsp_cancel(&all->symbol_server->client, all->symbol_waiting);
    *all->symbol_waiting = (ServerQuestion){0};
    all->symbol_waiting = NULL;
}

static void on_workspace_symbols(void *user, Status st, const LspSymbol *items, isize count,
                                 Str error) {
    ServerQuestion *slot = user;
    ServerQuestion q = *slot;
    Editor *ed = q.ed;
    LanguageServers *all = &ed->language_servers;
    ArenaMark mark;
    Status done;

    *slot = (ServerQuestion){0};
    if (all->symbol_waiting == slot) all->symbol_waiting = NULL;
    if (st == CX_ERR_CANCELLED || !still_asking(ed, &q)) return;
    if (st != CX_OK) {
        symbols_failed(ed, st, error);
        return;
    }
    mark = arena_mark(ed->scratch);
    done = add_symbols(ed, &q, items, count, (Str){0}, true);
    if (done != CX_OK) editor_message(ed, true, "Symbols: %s", status_name(done));
    arena_rewind(mark);
    editor_wake(ed);
}

Status language_servers_workspace_symbols(Editor *ed) {
    LanguageServer *s = current_server(ed, true);
    LanguageServers *all = &ed->language_servers;

    if (!s) return CX_OK;
    if (!s->client.can_workspace_symbols) {
        editor_message(ed, true, "%s cannot find symbols in the project", s->client.name);
        return CX_OK;
    }
    call_off_symbols(all);
    TRY(picker_begin(&ed->picker, "Workspace symbols", accept_workspace_symbol));
    ed->picker.place = place_of_item;
    all->symbol_server = s;
    all->symbol_asked = false;
    // Whatever was asked before is of no concern to this picker.
    all->asked++;
    return editor_open_picker(ed, NULL);
}

// Called before each frame: while the picker of the project's symbols is
// open, asks the server again whenever what is typed in it has changed, having
// called off the question before. The server is asked about what is
// typed and not what the picker shows, so a frame in which nothing has
// changed asks nothing.
static void follow_symbol_picker(Editor *ed) {
    LanguageServers *all = &ed->language_servers;
    LanguageServer *s = all->symbol_server;
    ServerQuestion *q = NULL;
    Str query;
    Status st;
    isize i;

    if (!s) return;
    if (ed->mode != MODE_PICKER || ed->picker.accept != accept_workspace_symbol) {
        call_off_symbols(all);
        all->symbol_server = NULL;
        return;
    }
    query = line_edit_text(&ed->picker.query);
    if (all->symbol_asked && str_eq(query, (Str){all->symbol_query, all->symbol_query_len})) return;
    if (s->client.state != LSP_READY || ed->buffer->server.server != s) return;
    call_off_symbols(all);
    for (i = 0; i < LANGUAGE_SERVERS_QUESTIONS_MAX && !q; i++) {
        if (!all->questions[i].ed) q = &all->questions[i];
    }
    memcpy(all->symbol_query, query.ptr, (usize)query.len);
    all->symbol_query_len = query.len;
    all->symbol_asked = true;
    st = q ? lsp_workspace_symbols(&s->client, query, on_workspace_symbols, q) : CX_ERR_BUSY;
    if (st == CX_ERR_BUSY) {
        editor_message(ed, true, "%s has too many questions waiting", s->client.name);
    } else if (st != CX_OK) {
        editor_message(ed, true, "Symbols: %s", status_name(st));
    } else {
        *q = (ServerQuestion){ed, 0, s->client.encoding, ++all->asked, ed->window->id,
                              ed->buffer->id, ed->doc->history.current, ed->doc->history_drops, 0};
        all->symbol_waiting = q;
    }
}

static void on_hover(void *user, Status st, Str text, bool markdown, Str error) {
    ServerQuestion *slot = user;
    ServerQuestion q = *slot;
    Editor *ed = q.ed;
    const Document *d = ed->doc;
    ArenaMark mark;

    *slot = (ServerQuestion){0};
    if (st == CX_ERR_CANCELLED || still_asking(ed, &q) != ed->window ||
        cursor_pos(d->text, selection_primary(&d->selection)) != q.cursor) {
        return;
    }
    mark = arena_mark(ed->scratch);
    if (st == CX_OK && markdown) st = markdown_to_text(ed->scratch, text, &text);
    if (st == CX_OK) {
        text = str_trim(text);
        if (text.len == 0) {
            editor_message(ed, false, "Nothing is said of what is under the cursor");
        } else {
            st = popup_show(ed, text);
        }
    }
    if (st == CX_ERR_IO) {
        editor_message(ed, true, "No hover: %.*s", (int)error.len, (const char *)error.ptr);
    } else if (st != CX_OK) {
        editor_message(ed, true, "Hover: %s", status_name(st));
    }
    arena_rewind(mark);
    editor_wake(ed);
}

Status language_servers_hover(Editor *ed) {
    LanguageServer *s = current_server(ed, true);
    LanguageServers *all = &ed->language_servers;
    ServerQuestion *q = NULL;
    Buffer *b = ed->buffer;
    isize at = cursor_pos(ed->doc->text, selection_primary(&ed->doc->selection)), i;
    Str uri;
    Status st;

    if (!s) return CX_OK;
    if (b->server.opened != s->generation) {
        editor_message(ed, false, "%s has not been told of this file yet", s->client.name);
        return CX_OK;
    }
    for (i = 0; i < LANGUAGE_SERVERS_QUESTIONS_MAX && !q; i++) {
        if (!all->questions[i].ed) q = &all->questions[i];
    }
    TRY(document_uri(ed->doc, ed->scratch, &uri));
    TRY(send_changes(ed, b, uri));
    st = q ? lsp_hover(&s->client, uri, lsp_position_at(ed->doc->text, at, s->client.encoding),
                       on_hover, q)
           : CX_ERR_BUSY;
    if (st == CX_ERR_UNSUPPORTED) {
        editor_message(ed, true, "%s cannot say what things are", s->client.name);
        return CX_OK;
    }
    if (st == CX_ERR_BUSY) {
        editor_message(ed, true, "%s has too many questions waiting", s->client.name);
        return CX_OK;
    }
    TRY(st);
    *q = (ServerQuestion){ed, 0, s->client.encoding, ++all->asked, ed->window->id, b->id,
                          ed->doc->history.current, ed->doc->history_drops, at};
    return CX_OK;
}

// --- Completion ------------------------------------------------------------------

// Bytes of a word typed before completions are asked for unasked: one
// character is too little to go on.
#define COMPLETION_WORD_MIN 2

// The window that asked `t`, a question asked while typing, if its answer is
// still wanted; NULL if not. That is while it is the question asked last (or,
// to resolve an item, part of it), its window is being edited in insert mode,
// the typing has not been made an undo step, and only the word it was asked
// from has been typed on, which leaves the text after the cursor as long as it
// was.
static Window *still_typing(Editor *ed, const TypingQuestion *t) {
    const ServerQuestion *q = &t->question;
    Window *asker = asked_last(ed, q);
    const Document *d;
    isize cursor;
    if (!asker || asker != ed->window || ed->mode != MODE_INSERT) return NULL;
    d = &asker->buffer->doc;
    cursor = selection_primary(&d->selection).head;
    if (d->history.current != q->revision || d->history_drops != q->history_drops ||
        cursor < t->from || text_word_start(d->text, cursor) > t->from ||
        (!t->resolving && d->text.len - cursor != t->text.len - q->cursor)) {
        return NULL;
    }
    return asker;
}

// A free place for a question asked while typing, or NULL.
static TypingQuestion *free_typing(LanguageServers *all) {
    isize i;
    for (i = 0; i < LANGUAGE_SERVERS_TYPING_MAX; i++) {
        if (!all->typing[i].question.ed) return &all->typing[i];
    }
    return NULL;
}

// Gives up on the questions asked while typing that are still waiting, or
// only those that ask more of an item: their answers would be about a word, or
// an item, that is no longer the one in hand.
static void cancel_typing(LanguageServers *all, bool resolving_only) {
    isize i;
    for (i = 0; i < LANGUAGE_SERVERS_TYPING_MAX; i++) {
        TypingQuestion *t = &all->typing[i];
        if (!t->question.ed || (resolving_only && !t->resolving)) continue;
        lsp_cancel(&t->server->client, t);
        rope_release(&t->text);
        *t = (TypingQuestion){0};
    }
}

// Shows what is said of the completion `item` (its detail, then its
// documentation, Markdown as its text without code fences) in the popup beside
// the menu, in place of what was there; nothing if nothing is said.
static Status show_documentation(Editor *ed, const LspCompletionItem *item) {
    ArenaMark mark = arena_mark(ed->scratch);
    Str doc = item->documentation;
    StrBuf text;
    Status st = CX_OK;
    popup_hide(ed);
    if (item->markdown) st = markdown_to_text(ed->scratch, doc, &doc);
    strbuf_init(&text, ed->scratch);
    if (st == CX_OK) st = strbuf_append(&text, str_trim(item->detail));
    if (st == CX_OK && text.len > 0 && str_trim(doc).len > 0) st = strbuf_append(&text, S("\n\n"));
    if (st == CX_OK) st = strbuf_append(&text, str_trim(doc));
    if (st == CX_OK && text.len > 0) st = popup_show(ed, strbuf_str(&text));
    arena_rewind(mark);
    return st;
}

// More of a completion, asked for when it was selected: its documentation,
// its detail and the edits elsewhere that go with it are kept with it, and
// shown if it is still selected. A server that cannot say more is not worth
// saying so of while typing: the item stays as it was.
static void on_resolved(void *user, Status st, const LspCompletionItem *items, isize count,
                        bool incomplete, Str error) {
    TypingQuestion *slot = user;
    TypingQuestion t = *slot;
    Editor *ed = t.question.ed;
    ServerCompletions *sc = &ed->language_servers.completions;
    const MenuItem *selected = menu_selected_item(&ed->menu);
    LspCompletionItem *item, more;
    Status done;
    (void)incomplete;
    (void)error;
    *slot = (TypingQuestion){0};
    if (st != CX_OK || count != 1 || !still_typing(ed, &t) || !selected ||
        selected->data != t.item) {
        return;
    }
    item = &sc->items[t.item];
    done = lsp_completion_item_copy(&sc->arena, &items[0], &more);
    if (done == CX_OK) {
        item->data = (Str){0}; // nothing more to ask
        if (more.documentation.len > 0) {
            item->documentation = more.documentation;
            item->markdown = more.markdown;
        }
        if (more.detail.len > 0) item->detail = more.detail;
        if (more.extra_count > 0) {
            item->extra = more.extra;
            item->extra_count = more.extra_count;
        }
        done = show_documentation(ed, item);
    }
    if (done != CX_OK) editor_message(ed, true, "Completion: %s", status_name(done));
    editor_wake(ed);
}

// The menu's selection is now `selected`: what is said of it is shown beside
// the menu, and if the server can say more, it is asked to.
static Status completion_selected(Editor *ed, const MenuItem *selected) {
    LanguageServers *all = &ed->language_servers;
    ServerCompletions *sc = &all->completions;
    const LspCompletionItem *item = &sc->items[selected->data];
    LanguageServer *s = sc->asked.server;
    const Document *d = ed->doc;
    TypingQuestion *t;
    Status st;
    cancel_typing(all, true);
    TRY(show_documentation(ed, item));
    t = free_typing(all);
    if (item->data.len == 0 || s->client.state != LSP_READY || !t) return CX_OK;
    st = lsp_completion_resolve(&s->client, item->data, on_resolved, t);
    if (st == CX_ERR_BUSY || st == CX_ERR_UNSUPPORTED) return CX_OK;
    TRY(st);
    // Not a question of its own: part of the completion question asked last.
    t->question = (ServerQuestion){ed, 0, s->client.encoding, all->asked, ed->window->id,
                                   ed->buffer->id, d->history.current, d->history_drops,
                                   selection_primary(&d->selection).head};
    t->server = s;
    t->from = ed->menu.from;
    t->resolving = true;
    t->item = (isize)selected->data;
    return CX_OK;
}

// Where `at`, a place in the text a completion was asked about with the
// cursor at `asked`, is in the text there is now, with the cursor at
// `cursor`: what was typed since lies between the word's start and the
// cursor (still_typing).
static isize place_since_asked(isize at, isize asked, isize cursor) {
    return at >= asked ? at + cursor - asked : at > cursor ? cursor : at;
}

// Puts the completion chosen in place of the word typed at each cursor, or of
// the range the server says, with the edits elsewhere that go with it made
// once, as one change in the undo step of the typing; then the cursors go to
// its first tab stop (snippet_session_begin). The server's ranges are in the
// text it was asked about, and are about the primary cursor; at each other
// cursor the same stretch around it is replaced, kept within its line.
static Status accept_completion(Editor *ed, const MenuItem *chosen) {
    ServerCompletions *sc = &ed->language_servers.completions;
    const TypingQuestion *t = &sc->asked;
    const LspCompletionItem *item = &sc->items[chosen->data];
    LspEncoding encoding = t->question.encoding;
    Document *d = ed->doc;
    const Selection *sel = &d->selection;
    isize asked = t->question.cursor, cursor = selection_primary(sel).head;
    isize cursors = sel->len, primary = sel->primary, extra = item->extra_count;
    isize from, to, i, e = 0, m = 0, n = 0;
    TextEdit *mine = ARENA_ARRAY(ed->scratch, TextEdit, cursors);
    TextEdit *all = ARENA_ARRAY(ed->scratch, TextEdit, extra + cursors);
    isize *at = ARENA_ARRAY(ed->scratch, isize, cursors);
    TextEdit *resolved = NULL;
    LspRange range;
    SnippetStop end;
    Snippet snippet;
    Transaction tr = {0};
    Str text;
    Status st;

    if (!mine || !all || !at) return CX_ERR_OOM;
    if (d->text.len - cursor != t->text.len - asked) {
        editor_message(ed, true,
                       "Cannot complete: the text has changed since the server was asked");
        return CX_OK;
    }
    // Line breaks as the document's before the tab stops are found, so that
    // their places are in the text put in.
    TRY(text_convert_line_breaks(ed->scratch, item->text, d->line_ending, &text));
    if (item->snippet) {
        TRY(snippet_parse(ed->scratch, text, &snippet));
    } else {
        end = (SnippetStop){0, text.len, text.len};
        snippet = (Snippet){text, &end, 1};
    }
    range = item->range;
    if (!item->has_range) {
        range.start = lsp_position_at(t->text, t->from, encoding);
        range.end = lsp_position_at(t->text, asked, encoding);
    }
    from = place_since_asked(lsp_position_offset(t->text, range.start, encoding), asked, cursor);
    to = place_since_asked(lsp_position_offset(t->text, range.end, encoding), asked, cursor);
    st = to < from ? CX_ERR_INVALID_ARG
                   : lsp_edit_resolve(ed->scratch, t->text, encoding, d->line_ending, item->extra,
                                      extra, &resolved);
    for (i = 0; st == CX_OK && i < cursors; i++) {
        isize head = sel->items[i].head;
        isize start = head - (cursor - from), stop = head + (to - cursor);
        if (i != primary) {
            isize line_start = text_line_start(d->text, head);
            isize line_end = text_line_end(d->text, head);
            start = start < line_start ? line_start : start;
            stop = stop > line_end ? line_end : stop < start ? start : stop;
        }
        mine[i] = (TextEdit){start, stop, snippet.text};
    }
    // The server's edits and the cursors' in one list, in order; the
    // server's first where they start at one place.
    while (st == CX_OK && (e < extra || m < cursors)) {
        if (m == cursors || (e < extra && place_since_asked(resolved[e].from, asked, cursor) <=
                                              mine[m].from)) {
            all[n++] = (TextEdit){place_since_asked(resolved[e].from, asked, cursor),
                                  place_since_asked(resolved[e].to, asked, cursor),
                                  resolved[e].text};
            e++;
        } else {
            all[n++] = mine[m++];
        }
    }
    if (st == CX_OK) st = changeset_from_edits(ed->scratch, d->text.len, all, n, &tr.changes);
    if (st == CX_ERR_INVALID_ARG) {
        editor_message(ed, true, "Cannot complete: its edits overlap");
        return CX_OK;
    }
    TRY(st);
    for (i = 0; i < cursors; i++) {
        at[i] = changeset_map_pos(&tr.changes, mine[i].to, ASSOC_AFTER) - snippet.text.len;
    }
    TRY(document_apply(d, &tr));
    return snippet_session_begin(ed, &snippet, at, cursors, primary);
}

// Sorts completions as the server says (by their sort text), then in the
// order it sent them.
static int compare_completions(const void *a, const void *b, void *ctx) {
    const LspCompletionItem *items = ctx;
    isize x = *(const isize *)a, y = *(const isize *)b;
    int c = str_compare(items[x].sort, items[y].sort);
    if (c != 0) return c;
    return x < y ? -1 : x > y;
}

// The server's completions for the word being typed: kept, and offered in the
// menu, sorted as the server says. What goes wrong is said only to someone
// who asked.
static void on_completion(void *user, Status st, const LspCompletionItem *items, isize count,
                          bool incomplete, Str error) {
    TypingQuestion *slot = user;
    TypingQuestion t = *slot;
    Editor *ed = t.question.ed;
    ServerCompletions *sc = &ed->language_servers.completions;
    ArenaMark mark;
    isize *order = NULL, i;
    Status done = CX_OK;

    *slot = (TypingQuestion){0};
    if (st == CX_ERR_CANCELLED || !still_typing(ed, &t)) {
        rope_release(&t.text);
        return;
    }
    editor_wake(ed);
    if (st != CX_OK || count == 0) {
        if (error.len == 0) error = str_from_cstr(status_name(st));
        if (t.invoked && st == CX_OK) {
            editor_message(ed, false, "No completions");
        } else if (t.invoked) {
            editor_message(ed, true, "No completions: %.*s", (int)error.len,
                           (const char *)error.ptr);
        }
        rope_release(&t.text);
        return;
    }
    mark = arena_mark(ed->scratch);
    rope_release(&sc->asked.text);
    sc->asked = t;
    sc->incomplete = incomplete;
    sc->count = 0;
    if (!sc->arena.base) done = arena_init(&sc->arena, MB(64));
    if (done == CX_OK) {
        arena_reset(&sc->arena);
        sc->items = ARENA_ARRAY(&sc->arena, LspCompletionItem, count);
        order = ARENA_ARRAY(ed->scratch, isize, count);
        if (!sc->items || !order) done = CX_ERR_OOM;
    }
    for (i = 0; done == CX_OK && i < count; i++) {
        done = lsp_completion_item_copy(&sc->arena, &items[i], &sc->items[i]);
        order[i] = i;
        sc->count++;
    }
    if (done == CX_OK) {
        sort_array(order, count, sizeof *order, compare_completions, sc->items);
        done = menu_begin(&ed->menu, accept_completion, completion_selected);
    }
    for (i = 0; done == CX_OK && i < count; i++) {
        const LspCompletionItem *item = &sc->items[order[i]];
        done = menu_add(&ed->menu, item->label, item->filter, (i64)order[i]);
    }
    if (done == CX_OK) done = menu_show(ed, t.from);
    if (done == CX_OK && !ed->menu.shown && t.invoked) {
        editor_message(ed, false, "No completions: none matches what has been typed");
    } else if (done != CX_OK) {
        menu_hide(ed);
        editor_message(ed, true, "Completion: %s", status_name(done));
    }
    arena_rewind(mark);
}

// Asks `s` what the word being typed at the primary cursor could be completed
// with, as typing `trigger` asks (empty: as the person asks), giving up on the
// questions asked while typing that are still waiting. CX_ERR_BUSY and
// CX_ERR_UNSUPPORTED as lsp_completion says them.
static Status ask_completion(Editor *ed, LanguageServer *s, Str trigger, bool invoked) {
    LanguageServers *all = &ed->language_servers;
    TypingQuestion *t;
    Buffer *b = ed->buffer;
    Document *d = ed->doc;
    isize cursor = selection_primary(&d->selection).head;
    Str uri;
    cancel_typing(all, false);
    t = free_typing(all);
    ASSERT(t);
    TRY(document_uri(d, ed->scratch, &uri));
    // The server must know the text the cursor is in.
    TRY(send_changes(ed, b, uri));
    TRY(lsp_completion(&s->client, uri, lsp_position_at(d->text, cursor, s->client.encoding),
                       trigger, on_completion, t));
    t->question = (ServerQuestion){ed, 0, s->client.encoding, ++all->asked, ed->window->id, b->id,
                                   d->history.current, d->history_drops, cursor};
    t->server = s;
    t->from = text_word_start(d->text, cursor);
    t->text = rope_retain(d->text);
    t->invoked = invoked;
    return CX_OK;
}

Status language_servers_complete(Editor *ed) {
    LanguageServer *s;
    Status st;
    if (ed->mode != MODE_INSERT) {
        editor_message(ed, false, "Completions are offered in insert mode");
        return CX_OK;
    }
    s = current_server(ed, true);
    if (!s) return CX_OK;
    if (ed->buffer->server.opened != s->generation) {
        editor_message(ed, false, "%s has not been told of this file yet", s->client.name);
        return CX_OK;
    }
    st = ask_completion(ed, s, (Str){0}, true);
    if (st == CX_ERR_UNSUPPORTED) {
        editor_message(ed, true, "%s cannot complete", s->client.name);
        return CX_OK;
    }
    if (st == CX_ERR_BUSY) {
        editor_message(ed, true, "%s has too many questions waiting", s->client.name);
        return CX_OK;
    }
    return st;
}

// A window showing `b`: the one with id `preferred` if it does, else any;
// NULL if none does.
static Window *window_showing(Editor *ed, const Buffer *b, i32 preferred) {
    Window *w = editor_window_by_id(ed, preferred);
    isize i;
    if (w && w->buffer == b) return w;
    for (i = 0; i < LAYOUT_NODES_MAX; i++) {
        if (ed->windows[i] && ed->windows[i]->buffer == b) return ed->windows[i];
    }
    return NULL;
}

// Runs the command line of the save that waited for formatting, as it was
// typed, now that the formatting is done or given up on. A save of one
// buffer is run in a window showing it, and the window being edited is
// then the one that was; a save of all buffers is run where it is.
static void resume_save(Editor *ed, Buffer *b) {
    LanguageServers *all = &ed->language_servers;
    i32 before = ed->window->id;
    Window *where = NULL;
    ArenaMark mark = arena_mark(ed->scratch);
    Str line = {0};
    Status done = CX_OK;

    all->save_waiting = false;
    if (all->save_buffer != 0) {
        where = window_showing(ed, b, all->save_window);
        if (!where) {
            Str name = editor_buffer_name(b);
            editor_message(ed, true, "Not saved: %.*s is not shown any more", (int)name.len,
                           (const char *)name.ptr);
            arena_rewind(mark);
            return;
        }
        done = editor_focus_window(ed, where);
    }
    // The line is copied: running it may wait for another save, which keeps its own.
    if (done == CX_OK) done = str_copy(ed->scratch, all->save_line, &line);
    if (done == CX_OK) done = typed_command_run(ed, line);
    // The command has said what went wrong, if anything did.
    (void)done;
    if (where) {
        Window *home = editor_window_by_id(ed, before);
        Status back = home ? editor_focus_window(ed, home) : CX_OK;
        (void)back;
    }
    arena_rewind(mark);
    editor_wake(ed);
}

// Why the answer to a question to format the document of `b` brings no edits,
// if `st` says it does not, with the server's own words `error` if it gave
// any: into `reason` (`cap` bytes), which is left as it is if `st` is CX_OK.
static void formatting_failed(const Buffer *b, Status st, Str error, char *reason, usize cap) {
    if (st == CX_ERR_CANCELLED) {
        snprintf(reason, cap, "the language server stopped");
    } else if (st == CX_ERR_TIMEOUT) {
        snprintf(reason, cap, "%s did not answer in time",
                 b->server.server ? b->server.server->client.name : "the language server");
    } else if (st != CX_OK && error.len > 0) {
        usize n = (usize)error.len < cap - 1 ? (usize)error.len : cap - 1;
        memcpy(reason, error.ptr, n);
        reason[n] = 0;
    } else if (st != CX_OK) {
        snprintf(reason, cap, "%s", status_name(st));
    }
}

// Makes the `count` edits a server answered a question to format the document
// of `b` with, in the text it was asked about and counting along lines in
// `encoding`, as one undo step, in `asker`, a window showing it, which is edited
// for that only (NULL if none shows it). On failure nothing is changed, and
// `reason` (`cap` bytes) says why: CX_ERR_INVALID_ARG if the edits overlap.
static Status apply_formatting(Editor *ed, Buffer *b, Window *asker, LspEncoding encoding,
                               const LspEdit *items, isize count, char *reason, usize cap) {
    Window *edited = ed->window;
    ArenaMark mark = arena_mark(ed->scratch);
    Transaction t = {0};
    TextEdit *edits = NULL;
    Status done = lsp_edit_resolve(ed->scratch, b->doc.text, encoding, b->doc.line_ending, items,
                                   count, &edits);
    if (done == CX_OK) {
        done = changeset_from_edits(ed->scratch, b->doc.text.len, edits, count, &t.changes);
    }
    if (done == CX_OK && asker) done = editor_focus_window(ed, asker);
    if (done == CX_OK) {
        done = document_apply(&b->doc, &t);
        if (done == CX_OK && asker) done = command_normalize_selection(ed);
        if (done == CX_OK) done = document_commit(&b->doc, ed->now_ms);
        if (asker) {
            Status back = editor_focus_window(ed, edited);
            if (done == CX_OK) done = back;
        }
    }
    if (done == CX_ERR_INVALID_ARG) {
        snprintf(reason, cap, "the language server's edits overlap");
    } else if (done != CX_OK) {
        snprintf(reason, cap, "%s", status_name(done));
    }
    arena_rewind(mark);
    return done;
}

// The answer to a question to format a document, which the user asked for or
// a save waits for. The edits are applied to the document of the buffer, as
// one undo step, in a window showing it, which is edited for that only
// (none, for a buffer that is shown nowhere). They are the server's for the
// text it was asked about: for a command still_asking says it still is; for
// a save the revision is compared. If the document stays as it was, the
// user is told, or for a save that is said after its own message, and the
// save goes on without formatting.
static void on_formatted(void *user, Status st, const LspEdit *items, isize count, Str error) {
    ServerQuestion *slot = user;
    ServerQuestion q = *slot;
    Editor *ed = q.ed;
    LanguageServers *all = &ed->language_servers;
    bool saving = all->save_waiting && slot == all->save_question;
    Buffer *b = saving ? editor_buffer_by_id(ed, q.buffer) : NULL;
    Window *asker = NULL;
    char reason[96] = "";
    const Document *d;

    *slot = (ServerQuestion){0};
    if (saving) {
        if (all->quitting) return;
        if (!b) {
            all->save_waiting = false;
            return;
        }
        asker = window_showing(ed, b, q.window);
    } else {
        if (st == CX_ERR_CANCELLED) return; // see on_places
        asker = still_asking(ed, &q);
        if (!asker) return;
        b = asker->buffer;
    }
    d = &b->doc;
    editor_wake(ed);
    formatting_failed(b, st, error, reason, sizeof reason);
    if (!reason[0] && saving &&
        (d->has_pending || d->history.current != q.revision ||
         d->history_drops != q.history_drops)) {
        snprintf(reason, sizeof reason, "the text changed meanwhile");
    }
    if (!reason[0] && count > 0) {
        // On failure the reason is said below.
        Status ignored = apply_formatting(ed, b, asker, q.encoding, items, count, reason,
                                          sizeof reason);
        (void)ignored;
    }
    if (!saving) {
        if (reason[0]) editor_message(ed, true, "Cannot format: %s", reason);
        return;
    }
    b->server.settled = true;
    b->server.settled_revision = b->doc.history.current;
    b->server.settled_drops = b->doc.history_drops;
    if (st == CX_ERR_TIMEOUT) {
        // Its other buffers would wait as long for the same silence.
        isize i;
        for (i = 0; i < ed->buffer_count; i++) {
            BufferServer *other = &ed->buffers[i]->server;
            if (other->server != b->server.server) continue;
            other->settled = true;
            other->settled_revision = ed->buffers[i]->doc.history.current;
            other->settled_drops = ed->buffers[i]->doc.history_drops;
        }
    }
    if (reason[0] && !all->save_note[0]) {
        snprintf(all->save_note, sizeof all->save_note, "not formatted: %s", reason);
    }
    resume_save(ed, b);
}

// Asks the server of `b` to format its document, for a save (which waits for
// the answer, and for no longer than LANGUAGE_SERVERS_SAVE_WAIT_MS) or not.
// CX_OK if it was asked; CX_ERR_BUSY if too many questions are waiting;
// another status if it could not be asked. The server must be ready and
// have the document open.
static Status ask_format(Editor *ed, Buffer *b, bool for_save) {
    LanguageServers *all = &ed->language_servers;
    LanguageServer *s = b->server.server;
    ServerQuestion *q = NULL;
    Str uri;
    isize i;

    for (i = 0; i < LANGUAGE_SERVERS_QUESTIONS_MAX && !q; i++) {
        if (!all->questions[i].ed) q = &all->questions[i];
    }
    if (!q) return CX_ERR_BUSY;
    TRY(document_uri(&b->doc, ed->scratch, &uri));
    // The server formats the text it knows, which must be the text there is.
    TRY(send_changes(ed, b, uri));
    TRY(lsp_format(&s->client, uri, NULL, editor_buffer_indent_width(ed, b),
                   editor_buffer_indent(ed, b) != 0,
                   for_save ? LANGUAGE_SERVERS_SAVE_WAIT_MS : 0, on_formatted, q));
    *q = (ServerQuestion){ed,
                          0,
                          s->client.encoding,
                          for_save ? all->asked : ++all->asked,
                          ed->window->id,
                          b->id,
                          b->doc.history.current,
                          b->doc.history_drops,
                          0};
    if (for_save) all->save_question = q;
    return CX_OK;
}

Status language_servers_format(Editor *ed) {
    LanguageServer *s = current_server(ed, true);
    Status st;

    if (!s) return CX_OK;
    if (ed->buffer->server.opened != s->generation) {
        editor_message(ed, false, "%s has not been told of this file yet", s->client.name);
        return CX_OK;
    }
    st = ask_format(ed, ed->buffer, false);
    if (st == CX_ERR_UNSUPPORTED) {
        editor_message(ed, true, "%s cannot format", s->client.name);
        return CX_OK;
    }
    if (st == CX_ERR_BUSY) {
        editor_message(ed, true, "%s has too many questions waiting", s->client.name);
        return CX_OK;
    }
    return st;
}

// --- Formatting selections, and where a thing is named ----------------------------

// The answer to the question to format one of the selections. Its edits are
// kept until every selection's answer is in, and then made with theirs; an
// answer that is an error, or no longer wanted (still_asking), gives up on
// them all.
static void on_selection_formatted(void *user, Status st, const LspEdit *items, isize count,
                                   Str error) {
    ServerQuestion *slot = user;
    ServerQuestion q = *slot;
    Editor *ed = q.ed;
    LanguageServers *all = &ed->language_servers;
    Window *asker;
    char reason[96] = "";
    Status done = CX_OK;
    isize i;

    *slot = (ServerQuestion){0};
    if (st == CX_ERR_CANCELLED || q.sequence != all->format_sequence) return;
    asker = still_asking(ed, &q);
    if (!asker) {
        all->format_sequence = 0;
        return;
    }
    formatting_failed(asker->buffer, st, error, reason, sizeof reason);
    for (i = 0; !reason[0] && done == CX_OK && i < count; i++) {
        LspEdit edit = {items[i].range, {0}};
        done = str_copy(&all->format_arena, items[i].text, &edit.text);
        if (done == CX_OK) done = ARRAY_PUSH(&all->format_arena, &all->format_edits, &edit);
    }
    if (done != CX_OK) snprintf(reason, sizeof reason, "%s", status_name(done));
    if (!reason[0] && --all->format_waiting > 0) return;
    all->format_sequence = 0;
    editor_wake(ed);
    if (!reason[0] && all->format_edits.len > 0) {
        // On failure the reason is said below.
        Status ignored =
            apply_formatting(ed, asker->buffer, asker, q.encoding, all->format_edits.items,
                             all->format_edits.len, reason, sizeof reason);
        (void)ignored;
    }
    if (reason[0]) editor_message(ed, true, "Cannot format: %s", reason);
}

Status language_servers_format_selections(Editor *ed) {
    LanguageServer *s = current_server(ed, true);
    LanguageServers *all = &ed->language_servers;
    const Selection *selection = &ed->doc->selection;
    Buffer *b = ed->buffer;
    Rope text = ed->doc->text;
    isize i, free_count = 0, next = 0;
    u64 sequence;
    Str uri;

    if (!s) return CX_OK;
    if (b->server.opened != s->generation) {
        editor_message(ed, false, "%s has not been told of this file yet", s->client.name);
        return CX_OK;
    }
    if (!s->client.can_format_range) {
        editor_message(ed, true, "%s cannot format a selection", s->client.name);
        return CX_OK;
    }
    for (i = 0; i < LANGUAGE_SERVERS_QUESTIONS_MAX; i++) free_count += !all->questions[i].ed;
    if (selection->len > LANGUAGE_SERVERS_QUESTIONS_MAX) {
        editor_message(ed, true, "Cannot format more than %d selections at once",
                       LANGUAGE_SERVERS_QUESTIONS_MAX);
        return CX_OK;
    }
    if (selection->len > free_count) {
        editor_message(ed, true, "%s has too many questions waiting", s->client.name);
        return CX_OK;
    }
    if (!all->format_arena.base) TRY(arena_init(&all->format_arena, MB(16)));
    arena_reset(&all->format_arena);
    all->format_edits.items = NULL;
    all->format_edits.len = 0;
    all->format_edits.cap = 0;
    TRY(document_uri(ed->doc, ed->scratch, &uri));
    TRY(send_changes(ed, b, uri));
    sequence = ++all->asked;
    all->format_sequence = sequence;
    all->format_waiting = 0;
    for (i = 0; i < selection->len; i++) {
        Range r = selection->items[i];
        LspRange range = {lsp_position_at(text, range_from(r), s->client.encoding),
                          lsp_position_at(text, range_to(r), s->client.encoding)};
        ServerQuestion *q;
        Status st;
        while (all->questions[next].ed) next++;
        q = &all->questions[next];
        st = lsp_format(&s->client, uri, &range, editor_buffer_indent_width(ed, b),
                        editor_buffer_indent(ed, b) != 0, 0, on_selection_formatted, q);
        if (st != CX_OK) {
            // The answers to those asked already are dropped when they come.
            all->format_sequence = 0;
            if (st != CX_ERR_BUSY) return st;
            editor_message(ed, true, "%s has too many questions waiting", s->client.name);
            return CX_OK;
        }
        *q = (ServerQuestion){ed, 0, s->client.encoding, sequence, ed->window->id, b->id,
                              ed->doc->history.current, ed->doc->history_drops, 0};
        all->format_waiting++;
    }
    return CX_OK;
}

// The answer to where the thing under the cursor is named: each place becomes
// a selection in the window that asked.
static void on_highlights(void *user, Status st, const LspRange *items, isize count, Str error) {
    ServerQuestion *slot = user;
    ServerQuestion q = *slot;
    Editor *ed = q.ed;
    Window *asker, *edited = ed->window;
    const Document *d;
    ArenaMark mark;
    Range *ranges;
    isize i, n = 0, primary = 0;
    Status done = CX_OK;

    *slot = (ServerQuestion){0};
    if (st == CX_ERR_CANCELLED) return; // see on_places
    asker = still_asking(ed, &q);
    if (!asker) return;
    editor_wake(ed);
    if (st != CX_OK) {
        if (error.len == 0) error = str_from_cstr(status_name(st));
        editor_message(ed, true, "No places: %.*s", (int)error.len, (const char *)error.ptr);
        return;
    }
    d = &asker->buffer->doc;
    mark = arena_mark(ed->scratch);
    ranges = ARENA_ARRAY(ed->scratch, Range, count > 0 ? count : 1);
    if (!ranges) done = CX_ERR_OOM;
    for (i = 0; done == CX_OK && i < count; i++) {
        isize from = offset_now(d, items[i].start, q.encoding, ASSOC_AFTER);
        isize to = offset_now(d, items[i].end, q.encoding, ASSOC_BEFORE);
        if (to < from) continue;
        if (from <= q.cursor && (q.cursor < to || from == to)) primary = n;
        ranges[n++] = cursor_widen(d->text, range_new(from, to));
    }
    if (done == CX_OK && n == 0) {
        editor_message(ed, false, "Nothing under the cursor is named anywhere");
    } else if (done == CX_OK) {
        done = editor_focus_window(ed, asker);
        if (done == CX_OK) {
            Status back;
            done = editor_select(ed, ranges, n, primary);
            back = editor_focus_window(ed, edited);
            if (done == CX_OK) done = back;
        }
    }
    if (done != CX_OK) editor_message(ed, true, "Select references: %s", status_name(done));
    arena_rewind(mark);
}

Status language_servers_highlight(Editor *ed) {
    LanguageServer *s = current_server(ed, true);
    LanguageServers *all = &ed->language_servers;
    ServerQuestion *q = NULL;
    Buffer *b = ed->buffer;
    isize at = cursor_pos(ed->doc->text, selection_primary(&ed->doc->selection)), i;
    Str uri;
    Status st;

    if (!s) return CX_OK;
    if (b->server.opened != s->generation) {
        editor_message(ed, false, "%s has not been told of this file yet", s->client.name);
        return CX_OK;
    }
    for (i = 0; i < LANGUAGE_SERVERS_QUESTIONS_MAX && !q; i++) {
        if (!all->questions[i].ed) q = &all->questions[i];
    }
    TRY(document_uri(ed->doc, ed->scratch, &uri));
    TRY(send_changes(ed, b, uri));
    st = q ? lsp_document_highlight(&s->client, uri,
                                    lsp_position_at(ed->doc->text, at, s->client.encoding),
                                    on_highlights, q)
           : CX_ERR_BUSY;
    if (st == CX_ERR_UNSUPPORTED) {
        editor_message(ed, true, "%s cannot say where things are named", s->client.name);
        return CX_OK;
    }
    if (st == CX_ERR_BUSY) {
        editor_message(ed, true, "%s has too many questions waiting", s->client.name);
        return CX_OK;
    }
    TRY(st);
    *q = (ServerQuestion){ed, 0, s->client.encoding, ++all->asked, ed->window->id, b->id,
                          ed->doc->history.current, ed->doc->history_drops, at};
    return CX_OK;
}

// Whether a save of `b` should first have its server format the document:
// the language's word on it, or the setting's, and the server able to, the
// document having changes, and no earlier save having seen to it already.
static bool wants_format_on_save(const Editor *ed, const Buffer *b) {
    const BufferServer *bs = &b->server;
    const Document *d = &b->doc;
    const Language *language = bs->language;
    bool on = language && language->format_on_save != LANGUAGE_SWITCH_UNSET
                  ? language->format_on_save == LANGUAGE_SWITCH_ON
                  : ed->format_on_save;
    if (!on || !bs->server || bs->opened != bs->server->generation ||
        bs->server->client.state != LSP_READY || !bs->server->client.can_format ||
        d->read_only || !document_is_modified(d)) {
        return false;
    }
    return !bs->settled || bs->settled_revision != d->history.current ||
           bs->settled_drops != d->history_drops;
}

bool language_servers_save_wait(Editor *ed, Str line, bool all_buffers) {
    LanguageServers *all = &ed->language_servers;
    isize i;

    if (!ed->loop || !ed->use_language_servers || all->quitting) return false;
    for (i = 0; i < ed->buffer_count; i++) {
        Buffer *b = ed->buffers[i];
        Status st = CX_OK;
        if ((!all_buffers && b != ed->buffer) || !wants_format_on_save(ed, b)) continue;
        if (all->save_waiting) {
            editor_message(ed, true, "A save is already waiting for the language server");
            return true;
        }
        if (!all->save_arena.base) st = arena_init(&all->save_arena, KB(64));
        if (st == CX_OK) {
            arena_reset(&all->save_arena);
            st = str_copy(&all->save_arena, line, &all->save_line);
        }
        if (st == CX_OK) st = ask_format(ed, b, true);
        if (st == CX_OK) {
            all->save_waiting = true;
            all->save_buffer = all_buffers ? 0 : b->id;
            all->save_window = ed->window->id;
            return true;
        }
        b->server.settled = true;
        b->server.settled_revision = b->doc.history.current;
        b->server.settled_drops = b->doc.history_drops;
        if (!all->save_note[0]) {
            snprintf(all->save_note, sizeof all->save_note, "not formatted: %s",
                     st == CX_ERR_BUSY ? "the language server has too many questions waiting"
                                       : status_name(st));
        }
    }
    return false;
}

void language_servers_save_done(Editor *ed, Status st) {
    LanguageServers *all = &ed->language_servers;
    if (all->save_note[0] && st == CX_OK && ed->message[0]) {
        editor_message(ed, false, "%s (%s)", ed->message, all->save_note);
    }
    all->save_note[0] = 0;
}

// The opening bracket of the call the primary cursor is in, if it is in one.
static bool call_bracket(const Editor *ed, isize *out) {
    isize head = selection_primary(&ed->doc->selection).head;
    return textobject_open_before(ed->doc->text, head,
                                  head > SIGNATURE_SCAN_MAX ? head - SIGNATURE_SCAN_MAX : 0, '(',
                                  ')', out);
}

// The answer to a signature help question: a popup above the cursor, if the
// cursor is still in the call it was asked about, in the window it was asked
// from, in insert mode, and no later question about a signature has been
// asked. Typing asked it unprompted, and says nothing of what it cannot show.
static void on_signature(void *user, Status st, const LspSignature *signature, Str error) {
    SignatureQuestion *slot = user;
    SignatureQuestion q = *slot;
    Editor *ed = q.ed;
    ArenaMark mark;
    StrBuf text;
    isize anchor, i;
    Status done = st;

    *slot = (SignatureQuestion){0};
    if (st == CX_ERR_CANCELLED || q.sequence != ed->language_servers.signature_asked ||
        ed->mode != MODE_INSERT || ed->window->id != q.window || ed->buffer->id != q.buffer ||
        !call_bracket(ed, &anchor) || anchor != q.anchor) {
        return;
    }
    editor_wake(ed);
    if (st == CX_OK && !signature) {
        popup_hide_signature(ed);
        if (!q.typed) editor_message(ed, false, "No signature for this call");
        return;
    }
    mark = arena_mark(ed->scratch);
    if (st == CX_OK) {
        strbuf_init(&text, ed->scratch);
        for (i = 0; i < signature->label.len && done == CX_OK; i++) {
            u8 c = signature->label.ptr[i];
            done = strbuf_append_byte(&text, c < ' ' || c == 0x7F ? ' ' : c);
        }
        if (done == CX_OK && signature->count > 1) {
            done = strbuf_appendf(&text, " (%d/%d)", (int)signature->index + 1,
                                  (int)signature->count);
        }
        if (done == CX_OK) {
            done = popup_show_signature(ed, strbuf_str(&text), signature->active_from,
                                        signature->active_to, anchor);
        }
    }
    if (done != CX_OK && !q.typed) {
        if (error.len > 0) {
            editor_message(ed, true, "No signature: %.*s", (int)error.len, (const char *)error.ptr);
        } else {
            editor_message(ed, true, "Signature help: %s", status_name(done));
        }
    }
    arena_rewind(mark);
}

// Asks `s`, the server of the document being edited, what call the cursor is
// in. Everything that stops it is said if a command asked, and not otherwise.
static Status ask_signature(Editor *ed, LanguageServer *s, bool typed) {
    LanguageServers *all = &ed->language_servers;
    SignatureQuestion *q = NULL;
    Buffer *b = ed->buffer;
    isize anchor, i;
    Str uri;
    Status st;

    if (!call_bracket(ed, &anchor)) {
        popup_hide_signature(ed);
        if (!typed) editor_message(ed, false, "The cursor is not in a call");
        return CX_OK;
    }
    for (i = 0; i < LANGUAGE_SERVERS_SIGNATURES_MAX && !q; i++) {
        if (!all->signatures[i].ed) q = &all->signatures[i];
    }
    TRY(document_uri(ed->doc, ed->scratch, &uri));
    TRY(send_changes(ed, b, uri));
    st = q ? lsp_signature_help(&s->client, uri,
                                lsp_position_at(ed->doc->text,
                                                selection_primary(&ed->doc->selection).head,
                                                s->client.encoding),
                                SIGNATURE_TIMEOUT_MS, on_signature, q)
           : CX_ERR_BUSY;
    if (st == CX_ERR_UNSUPPORTED || st == CX_ERR_BUSY) {
        if (!typed) {
            editor_message(ed, true, st == CX_ERR_BUSY ? "%s has too many questions waiting"
                                                       : "%s cannot say what call this is",
                           s->client.name);
        }
        return CX_OK;
    }
    TRY(st);
    *q = (SignatureQuestion){ed, ++all->signature_asked, ed->window->id, b->id, anchor, typed};
    return CX_OK;
}

// A document a workspace edit changes, with all its edits there, however
// many times the edit names it.
typedef struct EditTarget {
    Buffer *buffer;
    bool loaded; // read for the edit, and shown nowhere
    const LspEdit *edits;
    isize count;
    Transaction change;
} EditTarget;

// Makes the edits of `edit`, which the server `s` sent with `st` (see
// LspWorkspaceEditFn), all or none. A document is found among the buffers
// by its file; one that is not open is read into a buffer that no window
// shows, which is left changed and unsaved. Everything is worked out before
// anything is changed, and all is refused, the buffers read for it closed
// again, if a file cannot be read or may not be changed, if a document's
// edits overlap, or if an edit is for a version of a document other than
// its text now: one the server was not told of (any version, for a document
// not open in it), or one older than the text. Each document's edits are an
// undo step of their own. Says what was done, or why not, in the message
// line after `what`. Returns CX_OK if it was done; if not, `err` says why.
// Running out of memory while making them leaves the documents done before
// that changed, and is said.
static Status apply_workspace_edit(Editor *ed, const LanguageServer *s, Status st,
                                   const LspWorkspaceEdit *edit, Str error, const char *what,
                                   Err *err) {
    ArenaMark mark = arena_mark(ed->scratch);
    EditTarget *targets = NULL;
    isize count = 0, edits = 0, loaded = 0, done = 0, i, k;

    *err = (Err){0};
    if (st == CX_ERR_UNSUPPORTED) {
        ERR(err, st, "%.*s, which celix does not do", (int)error.len, (const char *)error.ptr);
    } else if (st != CX_OK) {
        if (error.len == 0) error = str_from_cstr(status_name(st));
        ERR(err, st, "%.*s", (int)error.len, (const char *)error.ptr);
    } else {
        targets = ARENA_ARRAY(ed->scratch, EditTarget, edit->count > 0 ? edit->count : 1);
        if (!targets) st = ERR(err, CX_ERR_OOM, "out of memory");
    }
    for (i = 0; st == CX_OK && i < edit->count; i++) {
        const LspDocumentEdit *de = &edit->documents[i];
        EditTarget *t = NULL;
        Buffer *b = NULL;
        Str path = {0}, shown;
        if (lsp_uri_to_path(ed->scratch, de->uri, &path) != CX_OK) {
            st = ERR(err, CX_ERR_INVALID_ARG, "%.*s is not a file here", (int)de->uri.len,
                     (const char *)de->uri.ptr);
            break;
        }
        shown = editor_display_path(ed, path);
        b = editor_buffer_for_path(ed, path);
        if (de->version != LSP_VERSION_UNKNOWN &&
            (!b || b->server.server != s || b->server.opened != s->generation ||
             de->version > b->server.version)) {
            st = ERR(err, CX_ERR_INVALID_ARG, "an edit is for a version of %.*s it was not told of",
                     (int)shown.len, (const char *)shown.ptr);
            break;
        }
        if (de->version != LSP_VERSION_UNKNOWN &&
            (de->version < b->server.version || b->doc.has_untold)) {
            st = ERR(err, CX_ERR_CHANGED, "an edit is for an older text of %.*s", (int)shown.len,
                     (const char *)shown.ptr);
            break;
        }
        if (!b) {
            st = editor_load_hidden(ed, path, &b, err);
            if (st != CX_OK) break;
            targets[count++] = (EditTarget){.buffer = b, .loaded = true};
            loaded++;
        }
        if (b->doc.read_only) {
            st = ERR(err, CX_ERR_READ_ONLY, "%.*s may not be changed", (int)shown.len,
                     (const char *)shown.ptr);
            break;
        }
        for (k = 0; k < count && !t; k++) {
            if (targets[k].buffer == b) t = &targets[k];
        }
        if (!t) {
            t = &targets[count++];
            *t = (EditTarget){.buffer = b};
        }
        if (t->count == 0) {
            t->edits = de->edits;
        } else if (de->count > 0) {
            LspEdit *joined = ARENA_ARRAY(ed->scratch, LspEdit, t->count + de->count);
            if (!joined) {
                st = ERR(err, CX_ERR_OOM, "out of memory");
                break;
            }
            memcpy(joined, t->edits, (usize)t->count * sizeof *joined);
            memcpy(joined + t->count, de->edits, (usize)de->count * sizeof *joined);
            t->edits = joined;
        }
        t->count += de->count;
        edits += de->count;
    }
    for (i = 0; st == CX_OK && i < count; i++) {
        Document *d = &targets[i].buffer->doc;
        TextEdit *resolved;
        st = lsp_edit_resolve(ed->scratch, d->text, s->client.encoding, d->line_ending,
                              targets[i].edits, targets[i].count, &resolved);
        if (st == CX_OK) {
            st = changeset_from_edits(ed->scratch, d->text.len, resolved, targets[i].count,
                                      &targets[i].change.changes);
        }
        if (st == CX_ERR_INVALID_ARG) {
            Str shown = editor_display_path(ed, d->path);
            ERR(err, st, "its edits to %.*s overlap", (int)shown.len, (const char *)shown.ptr);
        } else if (st != CX_OK) {
            ERR(err, st, "%s", status_name(st));
        }
    }
    if (st != CX_OK) {
        for (i = 0; i < count; i++) {
            if (!targets[i].loaded) continue;
            // Shown in no window, so closing it does nothing that can fail.
            Status ignored = editor_close_buffer(ed, targets[i].buffer);
            (void)ignored;
        }
        editor_message(ed, true, "%s: nothing changed: %s", what, err->msg);
        arena_rewind(mark);
        return st;
    }
    for (i = 0; st == CX_OK && i < count; i++) {
        Document *d = &targets[i].buffer->doc;
        // What was being typed there is a step of its own, before this one.
        st = document_commit(d, ed->now_ms);
        if (st == CX_OK) st = document_apply(d, &targets[i].change);
        if (st == CX_OK) st = document_commit(d, ed->now_ms);
        if (st == CX_OK) done++;
    }
    if (st == CX_OK && (ed->mode == MODE_NORMAL || ed->mode == MODE_SELECT)) {
        st = command_normalize_selection(ed);
    }
    arena_rewind(mark);
    if (st != CX_OK) {
        ERR(err, st, "changed %d of %d files, then: %s", (int)done, (int)count, status_name(st));
        editor_message(ed, true, "%s: %s", what, err->msg);
        return st;
    }
    if (loaded > 0) {
        editor_message(ed, false, "%s: %d edit%s in %d file%s (%d opened for it, not saved)", what,
                       (int)edits, edits == 1 ? "" : "s", (int)count, count == 1 ? "" : "s",
                       (int)loaded);
    } else {
        editor_message(ed, false, "%s: %d edit%s in %d file%s", what, (int)edits,
                       edits == 1 ? "" : "s", (int)count, count == 1 ? "" : "s");
    }
    return CX_OK;
}

// Opens the command line for a new name for the thing at `at` in the text
// being edited, holding its name now: `placeholder` if there is one, else
// the text in `range` (in the text the server knows, counting in
// `encoding`), else the word at `at`; nothing if `at` is on no word.
static Status ask_new_name(Editor *ed, Str placeholder, const LspRange *range,
                           LspEncoding encoding, isize at) {
    Rope text = ed->doc->text;
    u8 name[EDITOR_PROMPT_MAX];
    isize from = at, to = at;
    if (placeholder.len > 0) return command_open_prompt(ed, PROMPT_RENAME, placeholder);
    if (range) {
        from = offset_now(ed->doc, range->start, encoding, ASSOC_AFTER);
        to = offset_now(ed->doc, range->end, encoding, ASSOC_BEFORE);
    } else if (!textobject_word(text, at, false, false, &from, &to) ||
               rope_byte_at(text, from) == ' ' || rope_byte_at(text, from) == '\t') {
        from = to = at;
    }
    return command_open_prompt(ed, PROMPT_RENAME,
                               text_slice(text, from, to, name, (isize)sizeof name));
}

static void on_prepared(void *user, Status st, const LspRange *range, Str placeholder, Str error) {
    ServerQuestion *slot = user;
    ServerQuestion q = *slot;
    Editor *ed = q.ed;
    const Document *d = ed->doc;
    Status done;

    *slot = (ServerQuestion){0};
    if (st == CX_ERR_CANCELLED || still_asking(ed, &q) != ed->window ||
        cursor_pos(d->text, selection_primary(&d->selection)) != q.cursor) {
        return;
    }
    editor_wake(ed);
    if (st == CX_ERR_NOT_FOUND) {
        editor_message(ed, false, "Nothing to rename here");
        return;
    }
    if (st != CX_OK) {
        if (error.len == 0) error = str_from_cstr(status_name(st));
        editor_message(ed, true, "Cannot rename: %.*s", (int)error.len, (const char *)error.ptr);
        return;
    }
    done = ask_new_name(ed, placeholder, range, q.encoding, q.cursor);
    if (done != CX_OK) editor_message(ed, true, "Rename: %s", status_name(done));
}

Status language_servers_rename_symbol(Editor *ed) {
    LanguageServer *s = current_server(ed, true);
    LanguageServers *all = &ed->language_servers;
    ServerQuestion *q = NULL;
    Buffer *b = ed->buffer;
    isize at = cursor_pos(ed->doc->text, selection_primary(&ed->doc->selection)), i;
    Str uri;
    Status st;

    if (!s) return CX_OK;
    if (b->server.opened != s->generation) {
        editor_message(ed, false, "%s has not been told of this file yet", s->client.name);
        return CX_OK;
    }
    if (!s->client.can_rename) {
        editor_message(ed, true, "%s cannot rename", s->client.name);
        return CX_OK;
    }
    if (!s->client.can_prepare_rename) {
        return ask_new_name(ed, (Str){0}, NULL, s->client.encoding, at);
    }
    for (i = 0; i < LANGUAGE_SERVERS_QUESTIONS_MAX && !q; i++) {
        if (!all->questions[i].ed) q = &all->questions[i];
    }
    TRY(document_uri(ed->doc, ed->scratch, &uri));
    TRY(send_changes(ed, b, uri));
    st = q ? lsp_prepare_rename(&s->client, uri,
                                lsp_position_at(ed->doc->text, at, s->client.encoding),
                                on_prepared, q)
           : CX_ERR_BUSY;
    if (st == CX_ERR_BUSY) {
        editor_message(ed, true, "%s has too many questions waiting", s->client.name);
        return CX_OK;
    }
    TRY(st);
    *q = (ServerQuestion){ed, 0, s->client.encoding, ++all->asked, ed->window->id, b->id,
                          ed->doc->history.current, ed->doc->history_drops, at};
    return CX_OK;
}

static void on_renamed(void *user, Status st, const LspWorkspaceEdit *edit, Str error) {
    ServerQuestion *slot = user;
    ServerQuestion q = *slot;
    Editor *ed = q.ed;
    Window *asker;
    Err err;

    *slot = (ServerQuestion){0};
    if (st == CX_ERR_CANCELLED) return; // see on_places
    asker = still_asking(ed, &q);
    if (!asker || !asker->buffer->server.server) return;
    editor_wake(ed);
    // Said in the message line, which is all there is to do with it.
    st = apply_workspace_edit(ed, asker->buffer->server.server, st, edit, error, "Rename", &err);
    (void)st;
}

Status language_servers_rename(Editor *ed, Str name) {
    LanguageServer *s = current_server(ed, true);
    LanguageServers *all = &ed->language_servers;
    ServerQuestion *q = NULL;
    Buffer *b = ed->buffer;
    isize at = cursor_pos(ed->doc->text, selection_primary(&ed->doc->selection)), i;
    Str uri;
    Status st;

    if (!s) return CX_OK;
    if (name.len == 0) {
        editor_message(ed, true, "Rename: no new name given");
        return CX_OK;
    }
    if (b->server.opened != s->generation) {
        editor_message(ed, false, "%s has not been told of this file yet", s->client.name);
        return CX_OK;
    }
    for (i = 0; i < LANGUAGE_SERVERS_QUESTIONS_MAX && !q; i++) {
        if (!all->questions[i].ed) q = &all->questions[i];
    }
    TRY(document_uri(ed->doc, ed->scratch, &uri));
    TRY(send_changes(ed, b, uri));
    st = q ? lsp_rename(&s->client, uri, lsp_position_at(ed->doc->text, at, s->client.encoding),
                        name, on_renamed, q)
           : CX_ERR_BUSY;
    if (st == CX_ERR_UNSUPPORTED) {
        editor_message(ed, true, "%s cannot rename", s->client.name);
        return CX_OK;
    }
    if (st == CX_ERR_BUSY) {
        editor_message(ed, true, "%s has too many questions waiting", s->client.name);
        return CX_OK;
    }
    TRY(st);
    *q = (ServerQuestion){ed, 0, s->client.encoding, ++all->asked, ed->window->id, b->id,
                          ed->doc->history.current, ed->doc->history_drops, 0};
    return CX_OK;
}

Status language_servers_signature_help(Editor *ed) {
    LanguageServer *s = current_server(ed, true);
    if (!s) return CX_OK;
    if (ed->mode != MODE_INSERT) {
        editor_message(ed, true, "Signature help is shown while typing, in insert mode");
        return CX_OK;
    }
    if (ed->buffer->server.opened != s->generation) {
        editor_message(ed, false, "%s has not been told of this file yet", s->client.name);
        return CX_OK;
    }
    return ask_signature(ed, s, false);
}

Status language_servers_typed(Editor *ed, u32 codepoint) {
    const ServerCompletions *sc = &ed->language_servers.completions;
    LanguageServer *s = ed->buffer->server.server;
    const Document *d = ed->doc;
    isize cursor = selection_primary(&d->selection).head;
    u8 buf[LSP_TRIGGER_BYTES];
    Str before, trigger = {0};
    bool signature = false;
    Status st;
    i32 i;
    if (!s || s->client.state != LSP_READY || ed->buffer->server.opened != s->generation ||
        ed->mode != MODE_INSERT) {
        return CX_OK;
    }
    for (i = 0; i < s->client.signature_trigger_count; i++) {
        signature = signature || s->client.signature_triggers[i] == codepoint;
    }
    if (signature) TRY(ask_signature(ed, s, true));
    if (!s->client.can_complete) return CX_OK;
    // The longest of the server's triggers that the text before the cursor
    // ends with.
    before = text_slice(d->text, cursor < LSP_TRIGGER_BYTES ? 0 : cursor - LSP_TRIGGER_BYTES + 1,
                        cursor, buf, sizeof buf);
    for (i = 0; i < s->client.trigger_count; i++) {
        Str t = str_from_cstr(s->client.triggers[i]);
        if (t.len > trigger.len && str_ends_with(before, t)) trigger = t;
    }
    if (trigger.len == 0) {
        isize from = text_word_start(d->text, cursor);
        bool asked = ed->menu.shown && ed->menu.from == from && !sc->incomplete;
        for (i = 0; i < LANGUAGE_SERVERS_TYPING_MAX; i++) {
            const TypingQuestion *t = &ed->language_servers.typing[i];
            asked = asked || (t->question.ed && !t->resolving && t->from == from &&
                              still_typing(ed, t));
        }
        if (text_char_class(codepoint) != CHAR_WORD || cursor - from < COMPLETION_WORD_MIN ||
            asked) {
            return CX_OK;
        }
    }
    st = ask_completion(ed, s, trigger, false);
    return st == CX_ERR_BUSY || st == CX_ERR_UNSUPPORTED ? CX_OK : st;
}

void language_servers_settle_signature(Editor *ed) {
    const Popup *p = &ed->signature;
    isize anchor;
    if (!p->shown) return;
    if (ed->mode != MODE_INSERT || ed->window->id != p->window || ed->buffer->id != p->buffer ||
        !call_bracket(ed, &anchor) || anchor != p->anchor) {
        popup_hide_signature(ed);
    }
}

// --- Code actions ------------------------------------------------------------------

static void on_code_action_resolved(void *user, Status st, const LspCodeAction *items, isize count,
                                    Str error);

// The answer to a request to run an action's command. Only a failure is worth
// saying: what the command does, it does by asking for edits (on_apply_edit).
static void on_command_done(void *user, Status st, Str error) {
    ServerQuestion *slot = user;
    Editor *ed = slot->ed;
    *slot = (ServerQuestion){0};
    if (st == CX_OK || st == CX_ERR_CANCELLED) return;
    if (error.len == 0) error = str_from_cstr(status_name(st));
    editor_message(ed, true, "Code action failed: %.*s", (int)error.len, (const char *)error.ptr);
    editor_wake(ed);
}

// Does `action`, which `s` offered for the text being edited: makes its edits
// (apply_workspace_edit), then, if they were made, has the server run its
// command. One with neither is asked about again if `may_resolve` and the
// server can say more, and otherwise is said to do nothing.
static Status run_code_action(Editor *ed, LanguageServer *s, const LspCodeAction *action,
                              bool may_resolve) {
    LanguageServers *all = &ed->language_servers;
    ServerQuestion *q = NULL;
    bool resolve = !action->has_edit && !action->has_command && may_resolve &&
                   s->client.can_resolve_code_action;
    Status st;
    isize i;
    if (action->has_edit) {
        LspWorkspaceEdit edit;
        Str error = {0};
        Err err;
        st = lsp_code_action_edit(ed->scratch, action->json, &edit, &error);
        // What became of it is said in the message line.
        if (apply_workspace_edit(ed, s, st, &edit, error, "Code action", &err) != CX_OK) {
            return CX_OK;
        }
    }
    if (!action->has_command && !resolve) {
        if (!action->has_edit) {
            editor_message(ed, false, "%.*s: the language server gives nothing to do",
                           (int)action->title.len, (const char *)action->title.ptr);
        }
        return CX_OK;
    }
    for (i = 0; i < LANGUAGE_SERVERS_QUESTIONS_MAX && !q; i++) {
        if (!all->questions[i].ed) q = &all->questions[i];
    }
    if (!q) {
        st = CX_ERR_BUSY;
    } else if (resolve) {
        st = lsp_code_action_resolve(&s->client, action->json, on_code_action_resolved, q);
    } else {
        st = lsp_execute_command(&s->client, action->json, on_command_done, q);
    }
    if (st == CX_ERR_BUSY) {
        editor_message(ed, true, "%s has too many questions waiting", s->client.name);
        return CX_OK;
    }
    TRY(st);
    // Running a command is no new question: what was asked last still is.
    *q = (ServerQuestion){ed,
                          0,
                          s->client.encoding,
                          resolve ? ++all->asked : all->asked,
                          ed->window->id,
                          ed->buffer->id,
                          ed->doc->history.current,
                          ed->doc->history_drops,
                          cursor_pos(ed->doc->text, selection_primary(&ed->doc->selection))};
    return CX_OK;
}

// More of an action chosen that had neither edits nor a command: done now, if
// it is still wanted (as on_hover's answer is).
static void on_code_action_resolved(void *user, Status st, const LspCodeAction *items, isize count,
                                    Str error) {
    ServerQuestion *slot = user;
    ServerQuestion q = *slot;
    Editor *ed = q.ed;
    const Document *d = ed->doc;
    LanguageServer *s = ed->buffer->server.server;
    Status done;
    (void)count;
    *slot = (ServerQuestion){0};
    if (st == CX_ERR_CANCELLED || still_asking(ed, &q) != ed->window || !s ||
        cursor_pos(d->text, selection_primary(&d->selection)) != q.cursor) {
        return;
    }
    editor_wake(ed);
    if (st != CX_OK) {
        if (error.len == 0) error = str_from_cstr(status_name(st));
        editor_message(ed, true, "Code action: %.*s", (int)error.len, (const char *)error.ptr);
        return;
    }
    done = run_code_action(ed, s, &items[0], false);
    if (done != CX_OK) editor_message(ed, true, "Code action: %s", status_name(done));
}

// Does the action chosen from the menu, if the server that offered it is the
// one still running.
static Status accept_code_action(Editor *ed, const MenuItem *chosen) {
    ServerCodeActions *sca = &ed->language_servers.code_actions;
    LanguageServer *s = sca->server;
    if (s->client.state != LSP_READY || s->generation != sca->generation) {
        editor_message(ed, true, "Cannot do it: the language server has stopped since");
        return CX_OK;
    }
    return run_code_action(ed, s, &sca->items[chosen->data], true);
}

// The server's code actions for the selection: kept, and offered in the menu
// at the cursor, those it says are disabled left out.
static void on_code_actions(void *user, Status st, const LspCodeAction *items, isize count,
                            Str error) {
    ServerQuestion *slot = user;
    ServerQuestion q = *slot;
    Editor *ed = q.ed;
    ServerCodeActions *sca = &ed->language_servers.code_actions;
    const Document *d = ed->doc;
    LanguageServer *s = ed->buffer->server.server;
    Status done = CX_OK;
    isize i;

    *slot = (ServerQuestion){0};
    if (st == CX_ERR_CANCELLED || still_asking(ed, &q) != ed->window || !s ||
        cursor_pos(d->text, selection_primary(&d->selection)) != q.cursor) {
        return;
    }
    editor_wake(ed);
    if (st != CX_OK) {
        if (error.len == 0) error = str_from_cstr(status_name(st));
        editor_message(ed, true, "No code actions: %.*s", (int)error.len, (const char *)error.ptr);
        return;
    }
    sca->count = 0;
    sca->server = s;
    sca->generation = s->generation;
    if (!sca->arena.base) done = arena_init(&sca->arena, MB(16));
    if (done == CX_OK) {
        arena_reset(&sca->arena);
        sca->items = ARENA_ARRAY(&sca->arena, LspCodeAction, count > 0 ? count : 1);
        if (!sca->items) done = CX_ERR_OOM;
    }
    if (done == CX_OK) done = menu_begin(&ed->menu, accept_code_action, NULL);
    for (i = 0; done == CX_OK && i < count; i++) {
        LspCodeAction *kept = &sca->items[sca->count];
        if (items[i].disabled) continue;
        *kept = items[i];
        done = str_copy(&sca->arena, items[i].title, &kept->title);
        if (done == CX_OK) done = str_copy(&sca->arena, items[i].json, &kept->json);
        if (done == CX_OK) done = menu_add(&ed->menu, kept->title, (Str){0}, (i64)sca->count);
        sca->count++;
    }
    if (done == CX_OK && sca->count == 0) {
        editor_message(ed, false, "No code actions");
    } else if (done == CX_OK) {
        done = menu_show_list(ed);
    }
    if (done != CX_OK) {
        menu_hide(ed);
        editor_message(ed, true, "Code actions: %s", status_name(done));
    }
}

Status language_servers_code_actions(Editor *ed) {
    LanguageServer *s = current_server(ed, true);
    LanguageServers *all = &ed->language_servers;
    ServerQuestion *q = NULL;
    Buffer *b = ed->buffer;
    const Document *d = ed->doc;
    Range primary = selection_primary(&d->selection);
    isize from = range_from(primary), to = range_to(primary), count = 0, i;
    LspDiagnostic *overlapping;
    LspEncoding encoding;
    LspRange range;
    Str uri;
    Status st;

    if (!s) return CX_OK;
    if (b->server.opened != s->generation) {
        editor_message(ed, false, "%s has not been told of this file yet", s->client.name);
        return CX_OK;
    }
    for (i = 0; i < LANGUAGE_SERVERS_QUESTIONS_MAX && !q; i++) {
        if (!all->questions[i].ed) q = &all->questions[i];
    }
    TRY(document_uri(ed->doc, ed->scratch, &uri));
    // The server must know the text, and the places, sent.
    TRY(send_changes(ed, b, uri));
    encoding = s->client.encoding;
    overlapping = ARENA_ARRAY(ed->scratch, LspDiagnostic,
                              d->diagnostics.count > 0 ? d->diagnostics.count : 1);
    if (!overlapping) return CX_ERR_OOM;
    for (i = 0; i < d->diagnostics.count; i++) {
        const Diagnostic *item = &d->diagnostics.items[i];
        LspDiagnostic *out = &overlapping[count];
        // Overlapping: the same start, or each ends after the other starts.
        if (item->from != from && (to <= item->from || item->to <= from)) continue;
        out->range.start = lsp_position_at(d->text, item->from, encoding);
        out->range.end = lsp_position_at(d->text, item->to, encoding);
        // The two lists of severities are in the same order.
        out->severity = (LspSeverity)(LSP_ERROR + (i32)item->severity);
        out->message = item->said;
        out->source = item->source;
        out->code = item->code;
        out->code_number = item->code_number;
        out->unnecessary = (item->tags & DIAGNOSTIC_TAG_UNNECESSARY) != 0;
        out->deprecated = (item->tags & DIAGNOSTIC_TAG_DEPRECATED) != 0;
        out->data = item->data;
        count++;
    }
    range.start = lsp_position_at(d->text, from, encoding);
    range.end = lsp_position_at(d->text, to, encoding);
    st = q ? lsp_code_actions(&s->client, uri, range, overlapping, count, on_code_actions, q)
           : CX_ERR_BUSY;
    if (st == CX_ERR_UNSUPPORTED) {
        editor_message(ed, true, "%s offers no code actions", s->client.name);
        return CX_OK;
    }
    if (st == CX_ERR_BUSY) {
        editor_message(ed, true, "%s has too many questions waiting", s->client.name);
        return CX_OK;
    }
    TRY(st);
    *q = (ServerQuestion){ed, 0, encoding, ++all->asked, ed->window->id, b->id,
                          d->history.current, d->history_drops, cursor_pos(d->text, primary)};
    return CX_OK;
}

// How a server is doing, in a word; NULL if it is ready, which is the
// usual case and not worth saying.
static const char *state_word(const LanguageServer *s) {
    if (s->start_failed) return "not started";
    if (s->restart_timer) return "restarting";
    switch (s->client.state) {
    case LSP_READY: return NULL;
    case LSP_STARTING: return "starting";
    case LSP_STOPPING: return "stopping";
    case LSP_STOPPED: return "stopped";
    case LSP_FAILED: return "failed";
    }
    return NULL;
}

Str language_servers_status(Editor *ed, const Buffer *b) {
    LanguageServer *s = b->server.server;
    const char *state = s ? state_word(s) : NULL;
    const LspProgress *progress = s && !state ? lsp_client_progress(&s->client) : NULL;
    Str name;
    StrBuf out;
    Status st;
    if (!state && !progress) return (Str){0};
    name = server_name(s->language);
    strbuf_init(&out, ed->scratch);
    st = strbuf_append(&out, name);
    if (st == CX_OK) st = strbuf_append(&out, S(": "));
    if (st == CX_OK && state) st = strbuf_append(&out, str_from_cstr(state));
    if (st == CX_OK && progress) st = strbuf_append(&out, str_from_cstr(progress->title));
    if (st == CX_OK && progress && progress->message[0]) {
        st = strbuf_appendf(&out, " %s", progress->message);
    }
    if (st == CX_OK && progress && progress->percentage >= 0) {
        st = strbuf_appendf(&out, " %d%%", (int)progress->percentage);
    }
    return st == CX_OK ? strbuf_str(&out) : name;
}

Status language_servers_log(Editor *ed) {
    LanguageServer *s = current_server(ed, false);
    Str name, log;
    Err err = {0};
    Range end;
    Status st;
    if (!s) return CX_OK;
    name = server_name(s->language);
    TRY(byte_ring_read(&s->client.log, ed->scratch, &log));
    if (log.len == 0) {
        editor_message(ed, false, "%.*s has logged nothing", (int)name.len, (const char *)name.ptr);
        return CX_OK;
    }
    st = editor_open_text(ed, log, &err);
    if (st != CX_OK) {
        editor_message(ed, true, "%s", err.msg[0] ? err.msg : status_name(st));
        return st;
    }
    ed->doc->read_only = true;
    ed->doc->saved_revision = ed->doc->history.current;
    end = cursor_move(ed->doc->text, selection_primary(&ed->doc->selection), ed->doc->text.len,
                      false);
    return editor_select(ed, &end, 1, 0);
}
