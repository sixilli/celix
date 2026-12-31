#include "editor/language_servers.h"

#include <stdio.h>

#include "core/markdown.h"
#include "core/num.h"
#include "core/number.h"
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
#include "platform/job.h"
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

// A capability of a server, for able_server: the byte offset in LspClient of
// the flag that says it has it; CAN_ANY for none in particular.
#define CAN(flag) ((isize)offsetof(LspClient, flag))
#define CAN_ANY (-1)

// --- Finding things --------------------------------------------------------------

// The link of `bs` to `s`, if its document is open in the run of `s` there is
// now; NULL if not.
static ServerLink *open_link(BufferServer *bs, const LanguageServer *s) {
    isize i;
    for (i = 0; i < bs->count; i++) {
        if (bs->links[i].server == s && bs->links[i].opened == s->generation) return &bs->links[i];
    }
    return NULL;
}

// The first of the servers of `bs`, in the order its language names them,
// that is ready, has the document open and has the capability `can`
// (CAN(flag), or CAN_ANY); NULL if none has.
static LanguageServer *able_server(const BufferServer *bs, isize can) {
    isize i;
    for (i = 0; i < bs->count; i++) {
        LanguageServer *s = bs->links[i].server;
        if (s->client.state == LSP_READY && bs->links[i].opened == s->generation &&
            (can == CAN_ANY || *(const bool *)((const u8 *)&s->client + can))) {
            return s;
        }
    }
    return NULL;
}

// What a server's diagnostics are kept apart by (diagnostics_set): its place.
static i32 owner_of(const LanguageServer *s) {
    return (i32)(s - s->ed->language_servers.items);
}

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
        if (open_link(&b->server, s) &&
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

// The program's name, for messages and for naming it in a command: what
// languages.toml says, without its directory.
static Str server_name(const LanguageServer *s) {
    return path_base(s->command.args[0]);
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
static void on_diagnostics_refresh(void *user, LspClient *c);
static void on_tokens_refresh(void *user, LspClient *c);
static void on_lenses_refresh(void *user, LspClient *c);

static void on_state(void *user, LspClient *c) {
    LanguageServer *s = user;
    Editor *ed = s->ed;
    if (ed->language_servers.quitting) return;
    if (c->state == LSP_READY) s->was_ready = true;
    if (c->state == LSP_FAILED || c->state == LSP_STOPPED) workspace_diagnostics_clear(&s->closed);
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
// has moved on, and the places in it are wrong. It replaces only what this
// server said of the document before. A diagnostic's message has the
// server's code for it after, in brackets. A report for a file that is not
// open in the server is kept apart (LanguageServer.closed), and one for a
// file that is drops what was kept of it.
static void on_diagnostics(void *user, LspClient *c, Str uri, i64 version,
                           const LspDiagnostic *items, isize count) {
    LanguageServer *s = user;
    Editor *ed = s->ed;
    ArenaMark mark = arena_mark(ed->scratch);
    Buffer *b = buffer_for_uri(ed, s, uri);
    const ServerLink *link = b ? open_link(&b->server, s) : NULL;
    Diagnostic *list = NULL;
    Str path;
    isize i;
    Status ignored;

    if (lsp_uri_to_path(ed->scratch, uri, &path) == CX_OK &&
        path_normalize(ed->scratch, path, &path) == CX_OK) {
        Status kept = workspace_diagnostics_set(&s->closed, path, b ? NULL : items, b ? 0 : count);
        if (kept != CX_OK) {
            log_write(&ed->log, LOG_WARN, "%s: what it says of %.*s is not kept: %s", c->name,
                      (int)path.len, (const char *)path.ptr, status_name(kept));
        }
    }
    if (!link || (version != LSP_VERSION_UNKNOWN && version < link->version)) {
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
        list[i].related = items[i].related;
        list[i].related_count = items[i].related_count;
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
    // Out of memory for them: none from this server is better than a wrong
    // list, and that is what diagnostics_set leaves when it fails.
    ignored = diagnostics_set(&b->doc.diagnostics, owner_of(s), list, list ? count : 0,
                              b->doc.text.len);
    (void)ignored;
    editor_raise(ed, (EditorEvent){.kind = EDITOR_EVENT_DIAGNOSTICS_CHANGED, .buffer = b->id});
    arena_rewind(mark);
    editor_wake(ed);
}

// What a server says unasked comes while the user is about something else:
// a notification, as is the end of a piece of work it reported on.
static void on_server_message(void *user, LspClient *c, bool is_error, Str text) {
    LanguageServer *s = user;
    editor_notify(s->ed, is_error ? MESSAGE_ERROR : MESSAGE_INFO, "%s: %.*s", c->name,
                  (int)text.len, (const char *)text.ptr);
}

static void on_progress(void *user, LspClient *c) {
    LanguageServer *s = user;
    const LspProgress *ended = &c->progress_ended;
    if (ended->active) {
        editor_notify(s->ed, MESSAGE_INFO, "%s: %s done%s%s", c->name, ended->title,
                      ended->message[0] ? ": " : "", ended->message);
    }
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
// a program that is not installed as a note, and only the first time for it
// unless `asked`, as when the person has asked for it to be tried again; any
// other failure as an error.
static Status start(Editor *ed, LanguageServer *s, bool asked) {
    LanguageServers *all = &ed->language_servers;
    LspEvents events = {s,        on_state,        on_diagnostics,       on_server_message,
                        on_progress, on_apply_edit, &ed->log, on_diagnostics_refresh,
                        on_tokens_refresh, on_lenses_refresh};
    Err err = {0};
    Status st;
    u64 timeout_s = s->language->server_timeout_s > 0 ? (u64)s->language->server_timeout_s
                                                      : (u64)ed->language_server_timeout_s;
    s->generation++;
    workspace_diagnostics_clear(&s->closed);
    s->start_failed = false;
    s->was_ready = false;
    s->started_ms = loop_now_ms(ed->loop);
    st = lsp_client_start(&s->client, ed->loop, s->command.args, s->command.count, s->root,
                          s->language->config, timeout_s * 1000U, &events, &err);
    if (st != CX_OK) {
        bool said = false;
        isize i;
        s->start_failed = true;
        for (i = 0; i < all->missing_said_count; i++) {
            if (str_eq(all->missing_said[i], s->command.args[0])) said = true;
        }
        if (st == CX_ERR_NOT_FOUND && said && !asked) return st;
        if (st == CX_ERR_NOT_FOUND && !said && all->missing_said_count < LANGUAGE_SERVERS_MAX) {
            all->missing_said[all->missing_said_count++] = s->command.args[0];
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

// The server that runs `command` in the workspace `root`: the one there is,
// or one started now, for `language`. NULL if there is none and none can be
// started. With every place taken, one whose server could not be started is
// given up: the files that had it are left without it until :lsp-restart.
static LanguageServer *server_for(Editor *ed, Language *language, LanguageCommand command,
                                  Str root) {
    LanguageServers *all = &ed->language_servers;
    LanguageServer *free_slot = NULL, *given_up = NULL;
    Status st;
    isize i, k;
    for (i = 0; i < LANGUAGE_SERVERS_MAX; i++) {
        LanguageServer *s = &all->items[i];
        bool same = s->command.count == command.count;
        if (!s->language) {
            if (!free_slot) free_slot = s;
            continue;
        }
        for (k = 0; same && k < command.count; k++) {
            same = str_eq(s->command.args[k], command.args[k]);
        }
        if (same && str_eq(s->root, root) && !s->retiring) return s;
        if (s->start_failed && !given_up) given_up = s;
    }
    if (!free_slot && given_up) {
        for (i = 0; i < ed->buffer_count; i++) {
            BufferServer *bs = &ed->buffers[i]->server;
            isize n = 0;
            for (k = 0; k < bs->count; k++) {
                if (bs->links[k].server != given_up) bs->links[n++] = bs->links[k];
            }
            bs->count = n;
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
    free_slot->command = command;
    // A failure to start is kept in the slot, so that it is not tried at
    // every frame; it has been said.
    if (start(ed, free_slot, false) != CX_OK) free_slot->start_failed = true;
    return free_slot;
}

// Attaches a buffer to the servers its language names, in the order they are
// named, keeping what those it is attached to already know of it: when its
// language is new, and again when one could not be given a place
// (:lsp-restart).
static void find_servers(Editor *ed, Buffer *b) {
    BufferServer *bs = &b->server;
    Language *language = buffer_language(ed, b);
    ArenaMark mark = arena_mark(ed->scratch);
    ServerLink links[LANGUAGE_SERVERS_NAMED_MAX] = {0};
    Str full, root;
    isize i, k, n = 0;

    bs->language = language;
    if (!language || language->server_count == 0 || b->doc.path.len == 0 ||
        os_full_path(ed->scratch, b->doc.path, &full) != CX_OK ||
        workspace_root(ed->scratch, ed->scratch, path_dir(full), &root) != CX_OK) {
        arena_rewind(mark);
        return;
    }
    for (i = 0; i < language->server_count; i++) {
        LanguageServer *s = server_for(ed, language, language->servers[i], root);
        ServerLink link = {.server = s};
        if (!s) continue;
        for (k = 0; k < bs->count; k++) {
            if (bs->links[k].server == s) link = bs->links[k];
        }
        // The place given up for this one may be that of one named before it.
        for (k = 0; k < n && links[k].server != s; k++) continue;
        if (k < n) {
            memmove(&links[k], &links[k + 1], (usize)(n - k - 1) * sizeof *links);
            n--;
        }
        links[n++] = link;
    }
    memcpy(bs->links, links, (usize)n * sizeof *links);
    bs->count = n;
    arena_rewind(mark);
}

// --- Telling ---------------------------------------------------------------------

// Tells each server the document is open in of the changes made to it since
// they were last told: as changes to a server that takes them, if there are
// not too many, otherwise the whole text. A server that cannot be told is
// sent the whole text next time; the others are told all the same.
static Status send_changes(Editor *ed, Buffer *b, Str uri) {
    Document *d = &b->doc;
    BufferServer *bs = &b->server;
    ArenaMark mark = arena_mark(ed->scratch);
    bool whole = d->untold_lost;
    TextEdit *edits = NULL;
    LspChange *changes = NULL;
    isize count = 0, i, k;

    if (!d->has_untold) return CX_OK;
    // The changes as replacements in the text the servers know, front to back.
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
    if (!whole) {
        changes = ARENA_ARRAY(ed->scratch, LspChange, count > 0 ? count : 1);
        whole = !changes;
    }
    for (k = 0; k < bs->count; k++) {
        ServerLink *link = &bs->links[k];
        LspClient *c = &link->server->client;
        Status st;
        if (link->opened != link->server->generation || c->state != LSP_READY) continue;
        link->version++;
        if (whole || link->whole || !c->sync_incremental) {
            st = lsp_did_change_whole(c, uri, link->version, d->text);
        } else {
            // Back to front, so that each is where the server will find it: a
            // change further on has not yet moved the text before it. Places
            // counted as this server counts them.
            for (i = 0; i < count; i++) {
                const TextEdit *e = &edits[count - 1 - i];
                changes[i].range.start = lsp_position_at(d->untold_base, e->from, c->encoding);
                changes[i].range.end = lsp_position_at(d->untold_base, e->to, c->encoding);
                changes[i].text = e->text;
            }
            st = lsp_did_change(c, uri, link->version, changes, count);
        }
        // A server gone is found out and said elsewhere, and opens the
        // document afresh when it is back.
        link->whole = st != CX_OK;
    }
    arena_rewind(mark);
    return document_track_changes(d);
}

// Brings one buffer and its servers into step: tells those it is open in of
// its changes, then opens it in those that are ready and do not have it, so
// that all know the same text. A document whose file is still being read
// waits until all of it is there.
static void sync_buffer(Editor *ed, Buffer *b) {
    BufferServer *bs = &b->server;
    Document *d = &b->doc;
    ArenaMark mark;
    bool told = false, opening = false;
    Str uri;
    isize i;

    if (d->load) return;
    if (bs->language != buffer_language(ed, b)) {
        // A new language, or a first one: whatever it was open in are not
        // its servers any more.
        language_servers_closing(ed, b);
        document_untrack_changes(d);
        diagnostics_clear(&d->diagnostics);
        inlay_hints_clear(&d->inlay_hints);
        find_servers(ed, b);
    }
    for (i = 0; i < bs->count; i++) {
        ServerLink *link = &bs->links[i];
        LanguageServer *s = link->server;
        if (link->opened && (s->client.state != LSP_READY || link->opened != s->generation)) {
            // Gone, or not there yet: what it said no longer holds, and the
            // document will be opened afresh when it is back.
            Status ignored = diagnostics_set(&d->diagnostics, owner_of(s), NULL, 0,
                                             d->text.len); // with no items it cannot fail
            (void)ignored;
            link->opened = 0;
            bs->hints_held = false;
            inlay_hints_clear(&d->inlay_hints);
        }
        told = told || link->opened != 0;
        opening = opening || (!link->opened && s->client.state == LSP_READY);
    }
    // Nothing is told of changes that no server is to hear of.
    if (!told) document_untrack_changes(d);
    mark = arena_mark(ed->scratch);
    // Those that are to have it opened are told the text as it is now, which
    // is then what changes are told against: if they cannot be, they are tried
    // again at the next frame.
    if ((!told && !opening) || document_uri(d, ed->scratch, &uri) != CX_OK ||
        (told && send_changes(ed, b, uri) != CX_OK) ||
        (opening && document_track_changes(d) != CX_OK)) {
        arena_rewind(mark);
        return;
    }
    // What a server kept of the file while it was not open is its document's
    // to hold now.
    for (i = 0; opening && i < bs->count; i++) {
        ServerLink *link = &bs->links[i];
        LanguageServer *s = link->server;
        Str full;
        if (link->opened || s->client.state != LSP_READY) continue;
        if (lsp_did_open(&s->client, uri, bs->language->id, 1, d->text) == CX_OK) {
            EditorEvent ev = {.kind = EDITOR_EVENT_LSP_ATTACHED, .buffer = b->id};
            snprintf(ev.detail, sizeof ev.detail, "%s", s->client.name);
            editor_raise(ed, ev);
            *link = (ServerLink){.server = s, .opened = s->generation, .version = 1};
            if (s->closed.count > 0 && os_full_path(ed->scratch, d->path, &full) == CX_OK &&
                path_normalize(ed->scratch, full, &full) == CX_OK) {
                Status ignored = workspace_diagnostics_set(&s->closed, full, NULL, 0);
                (void)ignored; // with no items it cannot fail
            }
        }
    }
    arena_rewind(mark);
}

// Calls off the question about inlay hints that waits for its answer, and
// the one that waits to be asked.
static void stop_hints(LanguageServers *all) {
    if (all->hints.ed) lsp_cancel(&all->hints.server->client, &all->hints);
    all->hints.ed = NULL;
    if (all->hints_timer) loop_timer_cancel(all->hints_timer);
    all->hints_timer = NULL;
    all->hints_due.ed = NULL;
}

// The server's inlay hints, which replace those the document had, if the
// document is still as it was when they were asked about. Places are those
// of the text the server knew, brought up to date. A server that fails to
// answer is taken to have none for those lines, and is not asked again until
// the document changes.
static void on_inlay_hints(void *user, Status st, const LspInlayHint *items, isize count,
                           Str error) {
    HintsQuestion *slot = user, q = *slot;
    Editor *ed = q.ed;
    LanguageServer *s = q.server;
    ArenaMark mark;
    InlayHint *hints;
    Buffer *b;
    isize i;
    (void)error; // a hint is not worth a message
    slot->ed = NULL;
    if (st == CX_ERR_CANCELLED || ed->language_servers.quitting || !ed->inlay_hints) return;
    if (st != CX_OK) count = 0;
    b = editor_buffer_by_id(ed, q.buffer);
    if (!b || !open_link(&b->server, s) || b->doc.changes != q.changes) return;
    mark = arena_mark(ed->scratch);
    hints = ARENA_ARRAY(ed->scratch, InlayHint, count > 0 ? count : 1);
    for (i = 0; hints && i < count; i++) {
        hints[i] = (InlayHint){
            offset_now(&b->doc, items[i].position, s->client.encoding, ASSOC_AFTER), items[i].label,
            items[i].kind == LSP_INLAY_HINT_TYPE        ? INLAY_HINT_TYPE
            : items[i].kind == LSP_INLAY_HINT_PARAMETER ? INLAY_HINT_PARAMETER
                                                        : INLAY_HINT_OTHER,
            items[i].padding_left, items[i].padding_right};
    }
    b->server.hints_held = hints && inlay_hints_set(&b->doc.inlay_hints, ed->scratch, hints, count,
                                                    b->doc.text, ed->ambiguous_wide) == CX_OK;
    b->server.hints_changes = q.changes;
    b->server.hints_first_line = q.first_line;
    b->server.hints_end_line = q.end_line;
    arena_rewind(mark);
    editor_wake(ed);
}

// The text and the view have been left alone: the inlay hints that are due
// are asked for, calling off the question before, if the document is still
// as it was when they fell due. If they cannot be, the next frame finds them
// due again.
static void on_hints_due(void *user) {
    Editor *ed = user;
    LanguageServers *all = &ed->language_servers;
    HintsQuestion q = all->hints_due;
    LanguageServer *s = q.server;
    ArenaMark mark = arena_mark(ed->scratch);
    Buffer *b = editor_buffer_by_id(ed, q.buffer);
    Rope text;
    LspRange range;
    Str uri;
    stop_hints(all);
    if (all->quitting || !b || !open_link(&b->server, s) || s->client.state != LSP_READY ||
        b->doc.changes != q.changes) {
        return;
    }
    text = b->doc.text;
    range.start = (LspPosition){q.first_line, 0};
    range.end = q.end_line > text.newlines ? lsp_position_at(text, text.len, s->client.encoding)
                                           : (LspPosition){q.end_line, 0};
    if (document_uri(&b->doc, ed->scratch, &uri) == CX_OK &&
        lsp_inlay_hints(&s->client, uri, range, on_inlay_hints, &all->hints) == CX_OK) {
        all->hints = q;
    }
    arena_rewind(mark);
}

// Has the inlay hints of the lines around those the window being edited
// shows asked for when they are due (language_servers_sync), or drops every
// document's without the setting. Hints whose columns were counted with
// another `ambiguous-width` are dropped, to be asked for again.
static void sync_hints(Editor *ed) {
    LanguageServers *all = &ed->language_servers;
    Buffer *b = ed->buffer;
    BufferServer *bs = &b->server;
    LanguageServer *s = able_server(bs, CAN(can_inlay_hint));
    Document *d = &b->doc;
    const HintsQuestion *asked[2] = {&all->hints, &all->hints_due};
    LayoutRect area;
    isize from, to, first, last, margin, i;
    for (i = 0; i < ed->buffer_count; i++) {
        InlayHints *h = &ed->buffers[i]->doc.inlay_hints;
        if (ed->inlay_hints && (h->count == 0 || h->ambiguous_wide == ed->ambiguous_wide)) continue;
        inlay_hints_clear(h);
        ed->buffers[i]->server.hints_held = false;
    }
    if (!ed->inlay_hints) {
        stop_hints(all);
        return;
    }
    if (!s) return;
    area = editor_window_area(ed, ed->window);
    view_visible_range(ed->view, d, area.width, area.height, editor_columns(ed), ed->soft_wrap,
                       &from, &to);
    first = rope_byte_to_line(d->text, from);
    last = rope_byte_to_line(d->text, to);
    if (bs->hints_held && bs->hints_changes == d->changes && bs->hints_first_line <= first &&
        bs->hints_end_line > last) {
        return;
    }
    for (i = 0; i < 2; i++) {
        const HintsQuestion *q = asked[i];
        if (q->ed && q->buffer == b->id && q->changes == d->changes && q->first_line <= first &&
            q->end_line > last) {
            return;
        }
    }
    margin = num_max(area.height, 1);
    if (all->hints_timer) loop_timer_cancel(all->hints_timer);
    all->hints_timer = NULL;
    all->hints_due = (HintsQuestion){ed,
                                     s,
                                     b->id,
                                     d->changes,
                                     num_max(first - margin, 0),
                                     num_min(last + margin + 1, d->text.newlines + 1)};
    if (loop_timer_start(ed->loop, LANGUAGE_SERVERS_HINTS_DELAY_MS, 0, on_hints_due, ed,
                         &all->hints_timer, NULL) != CX_OK) {
        all->hints_timer = NULL;
        all->hints_due.ed = NULL;
    }
}

// The server to ask a question about the whole document of `b` (its semantic
// tokens, its code lenses), if it is due: a window shows it, it is whole, the
// first of its servers that has the capability `can` (CAN(flag)) has it open
// as it now is, and it has not been `asked` since it last changed, at its
// change `changes`. NULL if not.
static LanguageServer *shown_due(Editor *ed, const Buffer *b, isize can, bool asked, u64 changes) {
    LanguageServer *s;
    isize i;
    if ((asked && changes == b->doc.changes) || b->doc.has_untold || b->doc.load) return NULL;
    s = able_server(&b->server, can);
    for (i = 0; s && i < LAYOUT_NODES_MAX; i++) {
        if (ed->windows[i] && ed->windows[i]->buffer == b) return s;
    }
    return NULL;
}

// Has `fn` called once the text has been left alone for `delay_ms`, by
// `*timer`, if what is due, `stamp` (0: nothing), differs from what was due
// when it was last started, `*io_stamp`: that timer is called off first. If no
// timer can be started, the next frame tries again.
static void due_timer(Editor *ed, LoopTimer **timer, u64 *io_stamp, u64 stamp, u64 delay_ms,
                      LoopTimerFn fn) {
    if (stamp == *io_stamp) return;
    *io_stamp = stamp;
    if (*timer) loop_timer_cancel(*timer);
    *timer = NULL;
    if (stamp != 0 && loop_timer_start(ed->loop, delay_ms, 0, fn, ed, timer, NULL) != CX_OK) {
        *timer = NULL;
        *io_stamp = 0;
    }
}

// Is the server of `link` to be asked what is wrong with the document of `b`?
// It offers that and has the document open as the document now is, and has not
// been asked since the document was opened, the text last changed or it asked
// to be asked again.
static bool pull_due(const Buffer *b, const ServerLink *link) {
    const LanguageServer *s = link->server;
    return s->client.state == LSP_READY && s->client.can_pull_diagnostics &&
           link->opened == s->generation && !b->doc.has_untold &&
           (!link->pull_known || link->pull_changes != b->doc.changes);
}

// What a server says is wrong with a document, asked of it with
// lsp_diagnostic. The report replaces what that server said before, as a
// pushed one does, and so do the whole reports on other documents it carries;
// one that says nothing has changed leaves it. An answer that is an error,
// that cannot be read or that does not come is logged and changes nothing;
// one that says to ask again is asked again, once for the text as it is. An
// answer for a version older than the server was last told of, or for a
// document or server gone, is dropped.
static void on_pulled_document(void *user, Status st, bool unchanged, Str result_id,
                               const LspDiagnostic *items, isize count,
                               const LspDocumentDiagnostics *related, isize related_count,
                               Str error) {
    PullQuestion *slot = user, q = *slot;
    Editor *ed = q.ed;
    LanguageServer *s = q.server;
    ArenaMark mark;
    Buffer *b;
    ServerLink *link;
    isize i;
    slot->ed = NULL;
    if (st == CX_ERR_CANCELLED || ed->language_servers.quitting) return;
    b = editor_buffer_by_id(ed, q.buffer);
    link = b ? open_link(&b->server, s) : NULL;
    if (!link || link->version != q.version) return;
    if (st != CX_OK) {
        log_write(&ed->log, LOG_WARN, "%s: what is wrong with %.*s was not given: %s%s%.*s",
                  s->client.name, (int)b->doc.path.len, (const char *)b->doc.path.ptr,
                  status_name(st), error.len > 0 ? ": " : "", (int)error.len,
                  (const char *)error.ptr);
        if (st == CX_ERR_RETRY && !link->pull_retried) {
            link->pull_retried = true;
            link->pull_known = false;
            editor_wake(ed);
        }
        return;
    }
    link->pull_retried = false;
    if (!unchanged || result_id.len > 0) {
        link->pull_id_len = result_id.len <= LANGUAGE_SERVERS_RESULT_ID_MAX ? result_id.len : 0;
        if (link->pull_id_len > 0) memcpy(link->pull_id, result_id.ptr, (usize)link->pull_id_len);
    }
    mark = arena_mark(ed->scratch);
    if (!unchanged) {
        Str uri = {0};
        Status made = document_uri(&b->doc, ed->scratch, &uri);
        if (made == CX_OK) {
            on_diagnostics(s, &s->client, uri, q.version, items, count);
        } else {
            log_write(&ed->log, LOG_WARN, "%s: what it says of %.*s is not kept: %s",
                      s->client.name, (int)b->doc.path.len, (const char *)b->doc.path.ptr,
                      status_name(made));
        }
    }
    for (i = 0; i < related_count; i++) {
        on_diagnostics(s, &s->client, related[i].uri, LSP_VERSION_UNKNOWN, related[i].items,
                       related[i].count);
    }
    arena_rewind(mark);
}

// The text has been left alone: each server that is due is asked what is
// wrong with each document it has open. One that cannot be asked is not asked
// again for that text, and that is logged.
static void on_pull_due(void *user) {
    Editor *ed = user;
    LanguageServers *all = &ed->language_servers;
    isize i, k, j;
    if (all->pull_timer) loop_timer_cancel(all->pull_timer);
    all->pull_timer = NULL;
    all->pull_stamp = 0;
    for (i = 0; i < ed->buffer_count && !all->quitting; i++) {
        Buffer *b = ed->buffers[i];
        for (k = 0; k < b->server.count; k++) {
            ServerLink *link = &b->server.links[k];
            LanguageServer *s = link->server;
            ArenaMark mark = arena_mark(ed->scratch);
            PullQuestion *slot = NULL;
            Status st = CX_ERR_BUSY;
            Str uri = {0};
            if (!pull_due(b, link)) continue;
            for (j = 0; j < LANGUAGE_SERVERS_PULLS_MAX && !slot; j++) {
                if (!all->pulls[j].ed) slot = &all->pulls[j];
            }
            if (slot) st = document_uri(&b->doc, ed->scratch, &uri);
            if (st == CX_OK) {
                st = lsp_diagnostic(&s->client, uri, (Str){link->pull_id, link->pull_id_len},
                                    on_pulled_document, slot);
            }
            if (st == CX_OK) *slot = (PullQuestion){ed, s, b->id, link->version};
            if (link->pull_changes != b->doc.changes) link->pull_retried = false;
            link->pull_known = true;
            link->pull_changes = b->doc.changes;
            if (st != CX_OK) {
                log_write(&ed->log, LOG_WARN, "%s: could not ask what is wrong with %.*s: %s",
                          s->client.name, (int)b->doc.path.len, (const char *)b->doc.path.ptr,
                          status_name(st));
            }
            arena_rewind(mark);
        }
    }
}

// Has the servers that offer it asked what is wrong with the documents they
// have open, once the text has been left alone for
// LANGUAGE_SERVERS_PULL_DELAY_MS after it was opened or changed.
static void sync_pulls(Editor *ed) {
    LanguageServers *all = &ed->language_servers;
    u64 stamp = 0;
    isize i, k;
    for (i = 0; i < ed->buffer_count; i++) {
        const Buffer *b = ed->buffers[i];
        for (k = 0; k < b->server.count; k++) {
            if (pull_due(b, &b->server.links[k])) stamp += b->doc.changes + 1;
        }
    }
    due_timer(ed, &all->pull_timer, &all->pull_stamp, stamp, LANGUAGE_SERVERS_PULL_DELAY_MS,
              on_pull_due);
}

// The server says what it said may no longer hold: each document open in it
// is asked about again.
static void on_diagnostics_refresh(void *user, LspClient *c) {
    LanguageServer *s = user;
    Editor *ed = s->ed;
    isize i, k;
    log_write(&ed->log, LOG_DEBUG, "%s asked for diagnostics to be asked for again", c->name);
    for (i = 0; i < ed->buffer_count; i++) {
        BufferServer *bs = &ed->buffers[i]->server;
        for (k = 0; k < bs->count; k++) {
            if (bs->links[k].server == s) bs->links[k].pull_known = false;
        }
    }
    editor_wake(ed);
}

// --- Semantic tokens ---------------------------------------------------------------

// What each of the protocol's token types is called among the names of source
// text (syntax/scope.h, editor/theme.h); a type not here is called by its own
// name ("type", "function", "comment"), which a theme may style.
static const struct {
    const char *type;
    const char *name;
} TOKEN_NAMES[] = {
    {"namespace", "module"},
    {"class", "type"},
    {"enum", "type"},
    {"interface", "type"},
    {"struct", "type"},
    {"typeParameter", "type.parameter"},
    {"parameter", "variable.parameter"},
    {"property", "variable.member"},
    {"enumMember", "constant"},
    {"event", "variable.member"},
    {"method", "function.method"},
    {"macro", "function.macro"},
    {"modifier", "keyword.modifier"},
    {"regexp", "string.regexp"},
    {"decorator", "attribute"},
};

// The server to ask for the semantic tokens of the document of `b`, if they
// are due (shown_due) and the `semantic-tokens` setting is on: not asked
// since it last changed or the theme did.
static LanguageServer *tokens_due(Editor *ed, const Buffer *b) {
    if (!ed->semantic_tokens) return NULL;
    return shown_due(ed, b, CAN(can_tokens), b->server.tokens_asked, b->server.tokens_changes);
}

// An answer being decoded on a worker. It belongs to the LanguageServers, not
// to the buffer it is for, which may be gone before the job ends.
struct TokensDecode {
    Editor *ed;
    i32 buffer; // the id of the buffer it is for
    Job *job;
    // From job_start until `done`, the worker's: the snapshot of the text the
    // answer was given for, what to read it with, all in `arena`, and what it
    // makes of them.
    Arena arena;
    Rope text;
    LspEncoding encoding;
    const u32 *data;
    isize count;
    isize type_count;
    const u8 *scopes;
    isize library;
    SemanticSpan *spans;
    isize span_count;
    Status status;
};

// Calls off the question about the tokens of the buffer `id`, if one waits,
// and the decoding of an answer for `bs`, its BufferServer, if one runs.
static void call_off_tokens(LanguageServers *all, i32 id, BufferServer *bs) {
    isize i;
    for (i = 0; i < LANGUAGE_SERVERS_TOKENS_MAX; i++) {
        TokensQuestion *q = &all->tokens[i];
        if (q->ed && q->buffer == id) {
            lsp_cancel(&q->server->client, q);
            q->ed = NULL;
        }
    }
    if (bs->tokens_decode) job_cancel(bs->tokens_decode->job);
    bs->tokens_decode = NULL;
}

// The spans of the tokens the numbers `data` stand for in `text`
// (lsp_tokens_decode), in `a`: each in the style of source text `scopes` gives
// for its type, at [2 * type], or at [2 * type + 1] for one with the modifier
// bit `library` (-1: none). Touches nothing but what it is given, so that a
// worker may run it.
static Status tokens_to_spans(Arena *a, Rope text, LspEncoding encoding, const u32 *data,
                              isize count, isize type_count, const u8 *scopes, isize library,
                              SemanticSpan **out, isize *out_count) {
    LspToken *tokens;
    SemanticSpan *spans;
    isize n, i;
    *out = NULL;
    *out_count = 0;
    TRY(lsp_tokens_decode(a, text, encoding, data, count, type_count, &tokens, &n));
    spans = ARENA_ARRAY(a, SemanticSpan, n > 0 ? n : 1);
    if (!spans) return CX_ERR_OOM;
    for (i = 0; i < n; i++) {
        bool builtin = library >= 0 && (tokens[i].modifiers >> library & 1U) != 0;
        spans[i] = (SemanticSpan){tokens[i].from, tokens[i].to,
                                  scopes[2 * (isize)tokens[i].type + (builtin ? 1 : 0)]};
    }
    *out = spans;
    *out_count = n;
    return CX_OK;
}

// On a worker thread: the answer's spans.
static void decode_work(Job *job, void *user) {
    TokensDecode *r = user;
    if (job_is_cancelled(job)) return;
    r->status = tokens_to_spans(&r->arena, r->text, r->encoding, r->data, r->count, r->type_count,
                                r->scopes, r->library, &r->spans, &r->span_count);
}

// The text the server's answer about the tokens of `d` is in: the text it was
// last told of. False if there is none that can be named (changes it was not
// told of are lost).
static bool told_text(const Document *d, Rope *out) {
    *out = d->has_untold ? d->untold_base : d->text;
    return !(d->has_untold && d->untold_lost);
}

// Makes `spans`, decoded from an answer of `c` about the text the server last
// heard of, the tokens of the document of `b`, carried through the changes it
// has not been told of yet; or, on `st`, says why they were not used (`error`
// says more), in the log, and drops the tokens and the answer kept but for an
// answer that did not come.
static void tokens_take(Editor *ed, const LspClient *c, Buffer *b, Status st, Str error,
                        const SemanticSpan *spans, isize count) {
    SemanticTokens *t = &b->doc.semantic_tokens;
    if (st == CX_OK) st = semantic_tokens_set(t, spans, count);
    if (st == CX_OK && b->doc.has_untold) semantic_tokens_edit(t, &b->doc.untold);
    if (st == CX_OK) {
        editor_wake(ed);
        return;
    }
    log_write(&ed->log, LOG_WARN, "%s: the semantic tokens of %.*s were not used: %s%s%.*s",
              c->name, (int)b->doc.path.len, (const char *)b->doc.path.ptr, status_name(st),
              error.len > 0 ? ": " : "", (int)error.len, (const char *)error.ptr);
    if (st != CX_ERR_IO && st != CX_ERR_TIMEOUT) semantic_tokens_forget(t);
}

// Back on the main thread: the spans become the document's tokens if the
// answer is still the latest for it (none has replaced it, nor has anything
// dropped the tokens) and the text the server last heard of is still the text
// it was decoded against; otherwise they are dropped, and the tokens are asked
// for again, since the text has changed.
static void decode_done(void *user, bool cancelled) {
    TokensDecode *r = user;
    Editor *ed = r->ed;
    LanguageServers *all = &ed->language_servers;
    Buffer *b = cancelled || all->quitting ? NULL : editor_buffer_by_id(ed, r->buffer);
    Rope told;
    all->decodes_running--;
    if (b && b->server.tokens_decode == r) {
        b->server.tokens_decode = NULL;
        if (ed->semantic_tokens && told_text(&b->doc, &told) && told.root == r->text.root &&
            told.len == r->text.len) {
            tokens_take(ed, &b->server.tokens_server->client, b, r->status,
                        r->status == CX_ERR_INVALID_ARG ? S("tokens that cannot be read")
                                                        : (Str){0},
                        r->spans, r->span_count);
        }
    }
    rope_release(&r->text);
    arena_destroy(&r->arena);
    pool_free(&all->decodes, r);
}

// Hands the decoding of the `count` numbers `data`, about the text `text`, to
// a worker, as tokens_to_spans with the other arguments: copies of them and a
// snapshot of the text go with it. On failure nothing is started.
static Status decode_soon(Editor *ed, Buffer *b, const LspClient *c, Rope text, const u32 *data,
                          isize count, const u8 *scopes, isize library) {
    LanguageServers *all = &ed->language_servers;
    usize bytes = (usize)count * sizeof *data + (usize)(2 * c->token_type_count + 1) +
                  (usize)(count / LSP_TOKEN_NUMBERS + 1) * (sizeof(LspToken) + sizeof(SemanticSpan)) +
                  KB(64);
    TokensDecode *r;
    u32 *numbers;
    u8 *styles;
    Status st;
    if (!all->decodes_ready) {
        pool_init(&all->decodes, ed->perm, sizeof(TokensDecode), _Alignof(TokensDecode));
        all->decodes_ready = true;
    }
    r = pool_alloc_zero(&all->decodes);
    if (!r) return CX_ERR_OOM;
    st = arena_init(&r->arena, bytes);
    numbers = st == CX_OK ? ARENA_ARRAY(&r->arena, u32, count) : NULL;
    styles = numbers ? ARENA_ARRAY(&r->arena, u8, 2 * c->token_type_count + 1) : NULL;
    if (st == CX_OK && !styles) st = CX_ERR_OOM;
    if (st == CX_OK) {
        memcpy(numbers, data, (usize)count * sizeof *numbers);
        memcpy(styles, scopes, (usize)(2 * c->token_type_count + 1));
        *r = (TokensDecode){ed,      b->id, NULL,  r->arena, rope_retain(text), c->encoding,
                            numbers, count, c->token_type_count, styles, library, NULL,
                            0,       CX_OK};
        st = job_start(ed->loop, decode_work, decode_done, r, &r->job, NULL);
        if (st != CX_OK) rope_release(&r->text);
    }
    if (st != CX_OK) {
        if (r->arena.base) arena_destroy(&r->arena);
        pool_free(&all->decodes, r);
        return st;
    }
    all->decodes_running++;
    b->server.tokens_decode = r;
    return CX_OK;
}

// The style of source text each of the server's token types is drawn in, at
// [2 * type], and at [2 * type + 1] for one of the server's default library:
// what the theme styles the name of the type by (TOKEN_NAMES), with
// ".builtin" after it for the second. In `scratch`.
static Status token_scopes(Editor *ed, const LspClient *c, u8 **out) {
    u8 *scopes = ARENA_ARRAY(ed->scratch, u8, 2 * c->token_type_count + 1);
    isize k;
    usize n;
    *out = NULL;
    if (!scopes) return CX_ERR_OOM;
    for (k = 0; k < c->token_type_count; k++) {
        Str name = c->token_types[k], builtin;
        for (n = 0; n < ARRAY_COUNT(TOKEN_NAMES); n++) {
            if (str_eq(name, str_from_cstr(TOKEN_NAMES[n].type))) {
                name = str_from_cstr(TOKEN_NAMES[n].name);
            }
        }
        TRY(str_concat(ed->scratch, name, S(".builtin"), &builtin));
        scopes[2 * k] = theme_scope_for(&ed->theme, name);
        scopes[2 * k + 1] = theme_scope_for(&ed->theme, builtin);
    }
    *out = scopes;
    return CX_OK;
}

// The server's answer about the semantic tokens of a document. Changes are made
// to the answer kept, which must be the one the question named; the result is
// kept in its place, for a server that can answer with changes. If the server
// had the text as the document has it now, or as it was last told of it, the
// tokens replace the document's, carried through the changes it has not been
// told of yet; otherwise they are not drawn, and the next answer, which is due
// since the text has changed, says what is. An answer that cannot be read, or
// changes to another answer than the one kept, drops the tokens and the
// answer: the next question asks for all of them. Each is logged. An answer
// of LANGUAGE_SERVERS_TOKENS_JOB_MIN tokens or more is decoded on a worker
// (decode_soon), and replaces the document's tokens when it is done.
static void on_tokens(void *user, Status st, const LspTokensAnswer *answer, Str error) {
    TokensQuestion *slot = user, q = *slot;
    Editor *ed = q.ed;
    LanguageServer *s = q.server;
    const LspClient *c = &s->client;
    ArenaMark mark;
    Buffer *b;
    ServerLink *link;
    SemanticTokens *t;
    const u32 *data;
    isize count;
    Rope told;

    slot->ed = NULL;
    if (st == CX_ERR_CANCELLED || ed->language_servers.quitting || !ed->semantic_tokens) return;
    b = editor_buffer_by_id(ed, q.buffer);
    link = b ? open_link(&b->server, s) : NULL;
    if (!link || b->server.tokens_server != s) return;
    t = &b->doc.semantic_tokens;
    // Whatever this answer comes to, an earlier one being decoded is not wanted.
    if (b->server.tokens_decode) job_cancel(b->server.tokens_decode->job);
    b->server.tokens_decode = NULL;
    mark = arena_mark(ed->scratch);
    data = st == CX_OK ? answer->data : NULL;
    count = st == CX_OK ? answer->count : 0;
    if (st == CX_OK && answer->delta) {
        u32 *made = NULL;
        if (q.answer_stamp != t->answer_stamp || t->answer_id_len == 0) {
            st = CX_ERR_INVALID_ARG;
            error = S("changes to an answer it was not asked about");
        } else {
            st = lsp_tokens_apply_edits(ed->scratch, t->answer, t->answer_count, answer->edits,
                                        answer->edit_count, &made, &count);
            if (st == CX_ERR_INVALID_ARG) error = S("changes that do not fit its last answer");
        }
        data = made;
    }
    if (st == CX_OK) {
        bool kept = c->can_tokens_delta && answer->result_id.len > 0;
        st = semantic_tokens_keep(t, kept ? answer->result_id : (Str){0}, kept ? data : NULL,
                                  kept ? count : 0);
    }
    if (st == CX_OK && link->version == q.version && told_text(&b->doc, &told)) {
        SemanticSpan *spans = NULL;
        u8 *scopes = NULL;
        isize n = 0, i, library = -1;
        for (i = 0; i < c->token_modifier_count; i++) {
            if (str_eq(c->token_modifiers[i], S("defaultLibrary"))) library = i;
        }
        st = token_scopes(ed, c, &scopes);
        // A worker that cannot be had leaves it to be done here.
        if (st == CX_OK && count >= (isize)LANGUAGE_SERVERS_TOKENS_JOB_MIN * LSP_TOKEN_NUMBERS &&
            decode_soon(ed, b, c, told, data, count, scopes, library) == CX_OK) {
            arena_rewind(mark);
            return;
        }
        if (st == CX_OK) {
            st = tokens_to_spans(ed->scratch, told, c->encoding, data, count, c->token_type_count,
                                 scopes, library, &spans, &n);
        }
        if (st == CX_ERR_INVALID_ARG) error = S("tokens that cannot be read");
        tokens_take(ed, c, b, st, error, spans, n);
    } else if (st != CX_OK) {
        tokens_take(ed, c, b, st, error, NULL, 0);
    }
    arena_rewind(mark);
}

// The text has been left alone: the semantic tokens that are due are asked
// for, a question about a document's earlier text called off first. One that
// cannot be asked is not asked again for that text, and that is logged.
static void on_tokens_due(void *user) {
    Editor *ed = user;
    LanguageServers *all = &ed->language_servers;
    isize i, k;
    if (all->tokens_timer) loop_timer_cancel(all->tokens_timer);
    all->tokens_timer = NULL;
    all->tokens_stamp = 0;
    for (i = 0; i < ed->buffer_count && !all->quitting; i++) {
        Buffer *b = ed->buffers[i];
        BufferServer *bs = &b->server;
        const SemanticTokens *t = &b->doc.semantic_tokens;
        LanguageServer *s = tokens_due(ed, b);
        ArenaMark mark = arena_mark(ed->scratch);
        TokensQuestion *slot = NULL;
        Status st = CX_ERR_BUSY;
        Str uri = {0};
        const ServerLink *link = s ? open_link(bs, s) : NULL;
        if (!link) continue;
        call_off_tokens(all, b->id, bs);
        for (k = 0; k < LANGUAGE_SERVERS_TOKENS_MAX && !slot; k++) {
            if (!all->tokens[k].ed) slot = &all->tokens[k];
        }
        if (slot) st = document_uri(&b->doc, ed->scratch, &uri);
        if (st == CX_OK) {
            st = lsp_semantic_tokens(&s->client, uri, (Str){t->answer_id, t->answer_id_len},
                                     on_tokens, slot);
        }
        if (st == CX_OK) {
            *slot = (TokensQuestion){ed, s, b->id, link->version, t->answer_stamp};
        }
        bs->tokens_server = s;
        bs->tokens_generation = s->generation;
        bs->tokens_asked = true;
        bs->tokens_changes = b->doc.changes;
        if (st != CX_OK) {
            log_write(&ed->log, LOG_WARN, "%s: could not ask for the semantic tokens of %.*s: %s",
                      s->client.name, (int)b->doc.path.len, (const char *)b->doc.path.ptr,
                      status_name(st));
        }
        arena_rewind(mark);
    }
}

// Has the semantic tokens that are due asked for once the text has been left
// alone for LANGUAGE_SERVERS_TOKENS_DELAY_MS. What a document keeps of a server
// that is no longer the one to ask (it stopped, or another now comes first),
// or with the setting off, is dropped first: it is not that one's to change.
static void sync_tokens(Editor *ed) {
    LanguageServers *all = &ed->language_servers;
    u64 stamp = 0;
    isize i;
    for (i = 0; i < ed->buffer_count; i++) {
        Buffer *b = ed->buffers[i];
        BufferServer *bs = &b->server;
        const LanguageServer *s = able_server(bs, CAN(can_tokens));
        if (bs->tokens_server && (!ed->semantic_tokens || bs->tokens_server != s ||
                                  bs->tokens_generation != s->generation)) {
            call_off_tokens(all, b->id, bs);
            semantic_tokens_forget(&b->doc.semantic_tokens);
            bs->tokens_server = NULL;
            bs->tokens_asked = false;
        }
        if (tokens_due(ed, b)) stamp += b->doc.changes + 1;
    }
    due_timer(ed, &all->tokens_timer, &all->tokens_stamp, stamp, LANGUAGE_SERVERS_TOKENS_DELAY_MS,
              on_tokens_due);
}

// The server says what it said of the names may no longer hold: each document
// it gave tokens for is asked about again.
static void on_tokens_refresh(void *user, LspClient *c) {
    LanguageServer *s = user;
    Editor *ed = s->ed;
    isize i;
    log_write(&ed->log, LOG_DEBUG, "%s asked for semantic tokens to be asked for again", c->name);
    for (i = 0; i < ed->buffer_count; i++) {
        BufferServer *bs = &ed->buffers[i]->server;
        if (bs->tokens_server == s) bs->tokens_asked = false;
    }
    editor_wake(ed);
}

void language_servers_theme_changed(Editor *ed) {
    isize i;
    for (i = 0; i < ed->buffer_count; i++) {
        BufferServer *bs = &ed->buffers[i]->server;
        semantic_tokens_clear(&ed->buffers[i]->doc.semantic_tokens);
        bs->tokens_asked = false;
        if (bs->tokens_decode) job_cancel(bs->tokens_decode->job);
        bs->tokens_decode = NULL;
    }
}

// --- Code lenses -------------------------------------------------------------------

// The server to ask for the code lenses of the document of `b`, if they are
// due (shown_due) and the `code-lens` setting is on: not asked since the
// document last changed, or since the server said to ask again.
static LanguageServer *lenses_due(Editor *ed, const Buffer *b) {
    if (!ed->code_lens) return NULL;
    return shown_due(ed, b, CAN(can_code_lens), b->server.lens_asked, b->server.lens_changes);
}

// A free slot for a question about lenses, or NULL.
static LensQuestion *free_lens_slot(LanguageServers *all) {
    isize i;
    for (i = 0; i < LANGUAGE_SERVERS_LENSES_MAX; i++) {
        if (!all->lenses[i].ed) return &all->lenses[i];
    }
    return NULL;
}

// Calls off the questions about the lenses of the buffer `id` and about their
// commands; `lenses`, its document's, are no longer being resolved.
static void call_off_lenses(LanguageServers *all, i32 id, CodeLenses *lenses) {
    isize i;
    for (i = 0; i < LANGUAGE_SERVERS_LENSES_MAX; i++) {
        LensQuestion *q = &all->lenses[i];
        CodeLens *lens;
        if (!q->ed || q->buffer != id) continue;
        lsp_cancel(&q->server->client, q);
        lens = q->lens ? code_lens_find(lenses, q->lens) : NULL;
        if (lens) lens->resolving = false;
        q->ed = NULL;
    }
}

// The server's code lenses for a document, which replace those it had, if
// the server had the text as the document has it now, or as it was last told
// of it, their places brought up to date; otherwise they are dropped, and the
// next answer, which is due since the text has changed, says what they are. An
// answer that is an error, or does not come, is logged, and the lenses are as
// they were. A lens given without a command is unresolved, in the protocol's
// word: its command is to be had by codeLens/resolve. From a server that does
// not offer that, it can never have one, to show or to run, and is not kept.
static void on_lenses(void *user, Status st, const LspCodeLens *items, isize count, Str error) {
    LensQuestion *slot = user, q = *slot;
    Editor *ed = q.ed;
    LanguageServer *s = q.server;
    ArenaMark mark;
    CodeLens *lenses;
    ServerLink *link;
    Buffer *b;
    Rope told;
    isize i, kept = 0;
    slot->ed = NULL;
    if (st == CX_ERR_CANCELLED || ed->language_servers.quitting || !ed->code_lens) return;
    b = editor_buffer_by_id(ed, q.buffer);
    link = b ? open_link(&b->server, s) : NULL;
    if (!link || b->server.lens_server != s) return;
    if (st == CX_OK && (link->version != q.version || !told_text(&b->doc, &told))) return;
    mark = arena_mark(ed->scratch);
    lenses = st == CX_OK ? ARENA_ARRAY(ed->scratch, CodeLens, count > 0 ? count : 1) : NULL;
    if (st == CX_OK && !lenses) st = CX_ERR_OOM;
    for (i = 0; lenses && i < count; i++) {
        if (!items[i].has_command && !s->client.can_resolve_code_lens) continue;
        lenses[kept++] = (CodeLens){offset_now(&b->doc, items[i].range.start, s->client.encoding,
                                               ASSOC_AFTER),
                                    0, items[i].title, items[i].json, false, false};
    }
    if (st == CX_OK) st = code_lens_set(&b->doc.code_lenses, ed->scratch, lenses, kept);
    if (st != CX_OK) {
        log_write(&ed->log, LOG_WARN, "%s: the code lenses of %.*s were not used: %s%s%.*s",
                  s->client.name, (int)b->doc.path.len, (const char *)b->doc.path.ptr,
                  status_name(st), error.len > 0 ? ": " : "", (int)error.len,
                  (const char *)error.ptr);
    }
    arena_rewind(mark);
    editor_wake(ed);
}

// The text has been left alone: the code lenses that are due are asked for, a
// question about a document's earlier text called off first. One that cannot
// be asked is not asked again for that text, and that is logged.
static void on_lenses_due(void *user) {
    Editor *ed = user;
    LanguageServers *all = &ed->language_servers;
    isize i;
    if (all->lens_timer) loop_timer_cancel(all->lens_timer);
    all->lens_timer = NULL;
    all->lens_stamp = 0;
    for (i = 0; i < ed->buffer_count && !all->quitting; i++) {
        Buffer *b = ed->buffers[i];
        BufferServer *bs = &b->server;
        LanguageServer *s = lenses_due(ed, b);
        ArenaMark mark = arena_mark(ed->scratch);
        LensQuestion *slot;
        Status st = CX_ERR_BUSY;
        Str uri = {0};
        const ServerLink *link = s ? open_link(bs, s) : NULL;
        if (!link) continue;
        call_off_lenses(all, b->id, &b->doc.code_lenses);
        slot = free_lens_slot(all);
        if (slot) st = document_uri(&b->doc, ed->scratch, &uri);
        if (st == CX_OK) st = lsp_code_lenses(&s->client, uri, on_lenses, slot);
        if (st == CX_OK) *slot = (LensQuestion){ed, s, b->id, link->version, 0, false};
        bs->lens_server = s;
        bs->lens_generation = s->generation;
        bs->lens_asked = true;
        bs->lens_changes = b->doc.changes;
        if (st != CX_OK) {
            log_write(&ed->log, LOG_WARN, "%s: could not ask for the code lenses of %.*s: %s",
                      s->client.name, (int)b->doc.path.len, (const char *)b->doc.path.ptr,
                      status_name(st));
        }
        arena_rewind(mark);
    }
}

static Status run_lens(Editor *ed, Buffer *b, CodeLens *lens);
static void on_command_done(void *user, Status st, Str error);

// The command of a lens, asked for because it was on screen, or because it is
// to be run (LensQuestion.run), which it then is. A server that does not give
// it is logged, and not asked about that lens again; if the lens was to be
// run, that is said in the message line.
static void on_lens_resolved(void *user, Status st, const LspCodeLens *items, isize count,
                             Str error) {
    LensQuestion *slot = user, q = *slot;
    Editor *ed = q.ed;
    Buffer *b;
    CodeLens *lens;
    Status done;
    (void)count;
    slot->ed = NULL;
    if (st == CX_ERR_CANCELLED || ed->language_servers.quitting) return;
    b = editor_buffer_by_id(ed, q.buffer);
    lens = b && b->server.lens_server == q.server ? code_lens_find(&b->doc.code_lenses, q.lens)
                                                  : NULL;
    if (!lens) return;
    lens->resolving = false;
    if (st == CX_OK) st = code_lens_resolved(&b->doc.code_lenses, lens, items[0].title, items[0].json);
    if (st != CX_OK) {
        lens->failed = true;
        if (error.len == 0) error = str_from_cstr(status_name(st));
        log_write(&ed->log, LOG_WARN, "%s: the command of a code lens of %.*s was not given: %.*s",
                  q.server->client.name, (int)b->doc.path.len, (const char *)b->doc.path.ptr,
                  (int)error.len, (const char *)error.ptr);
        if (q.run) {
            editor_message(ed, true, "Code lens: %.*s", (int)error.len, (const char *)error.ptr);
        }
        editor_wake(ed);
        return;
    }
    editor_wake(ed);
    if (!q.run) return;
    done = run_lens(ed, b, lens);
    if (done != CX_OK) editor_message(ed, true, "Code lens: %s", status_name(done));
}

// Has the server whose lenses those of `b` are run the command of `lens`, one
// of them: at once if it has its command, or once that has been asked for.
// Says in the message line why not, if it cannot.
static Status run_lens(Editor *ed, Buffer *b, CodeLens *lens) {
    LanguageServers *all = &ed->language_servers;
    LanguageServer *s = b->server.lens_server;
    ServerLink *link = s && s->generation == b->server.lens_generation &&
                               s->client.state == LSP_READY
                           ? open_link(&b->server, s)
                           : NULL;
    ServerQuestion *q = NULL;
    LensQuestion *slot;
    Status st;
    isize i;
    if (!link) {
        editor_message(ed, true, "Cannot run it: the language server has stopped since");
        return CX_OK;
    }
    if (lens->title.len == 0) {
        if (lens->failed || !s->client.can_resolve_code_lens) {
            editor_message(ed, true, "The code lens has no command");
            return CX_OK;
        }
        slot = free_lens_slot(all);
        st = slot ? lsp_code_lens_resolve(&s->client, lens->json, on_lens_resolved, slot)
                  : CX_ERR_BUSY;
        if (st == CX_OK) {
            *slot = (LensQuestion){ed, s, b->id, link->version, lens->id, true};
            lens->resolving = true;
        }
    } else {
        for (i = 0; i < LANGUAGE_SERVERS_QUESTIONS_MAX && !q; i++) {
            if (!all->questions[i].ed) q = &all->questions[i];
        }
        st = q ? lsp_execute_command(&s->client, lens->json, on_command_done, q) : CX_ERR_BUSY;
        if (st == CX_OK) {
            *q = (ServerQuestion){ed,
                                  0,
                                  s->client.encoding,
                                  all->asked,
                                  ed->window->id,
                                  b->id,
                                  b->doc.history.current,
                                  b->doc.history_drops,
                                  cursor_pos(b->doc.text, selection_primary(&b->doc.selection)),
                                  s};
            editor_message(ed, false, "Running %.*s", (int)lens->title.len,
                           (const char *)lens->title.ptr);
        }
    }
    if (st == CX_ERR_BUSY) {
        editor_message(ed, true, "%s has too many questions waiting", s->client.name);
        return CX_OK;
    }
    if (st == CX_ERR_INVALID_ARG) {
        editor_message(ed, true, "The code lens cannot be read: %s gave it wrong", s->client.name);
        return CX_OK;
    }
    return st;
}

// Has the code lenses that are due asked for once the text has been left alone
// for LANGUAGE_SERVERS_LENS_DELAY_MS, and the commands of those on screen in
// any window that have none (resolved), as many as there are slots for, a
// question each. What a document keeps of a server that is no longer the one
// to ask, or with the setting off, is dropped first.
static void sync_lenses(Editor *ed) {
    LanguageServers *all = &ed->language_servers;
    u64 stamp = 0;
    isize i, k;
    for (i = 0; i < ed->buffer_count; i++) {
        Buffer *b = ed->buffers[i];
        BufferServer *bs = &b->server;
        const LanguageServer *s = able_server(bs, CAN(can_code_lens));
        if (bs->lens_server && (!ed->code_lens || bs->lens_server != s ||
                                bs->lens_generation != s->generation)) {
            call_off_lenses(all, b->id, &b->doc.code_lenses);
            code_lens_clear(&b->doc.code_lenses);
            bs->lens_server = NULL;
            bs->lens_asked = false;
        }
        if (lenses_due(ed, b)) stamp += b->doc.changes + 1;
    }
    due_timer(ed, &all->lens_timer, &all->lens_stamp, stamp, LANGUAGE_SERVERS_LENS_DELAY_MS,
              on_lenses_due);
    for (i = 0; i < LAYOUT_NODES_MAX && ed->code_lens; i++) {
        Window *w = ed->windows[i];
        Buffer *b = w ? w->buffer : NULL;
        LanguageServer *s = b ? b->server.lens_server : NULL;
        CodeLenses *l = b ? &b->doc.code_lenses : NULL;
        const ServerLink *link;
        LayoutRect area;
        isize from, to;
        if (!s || l->count == 0 || !s->client.can_resolve_code_lens ||
            s->client.state != LSP_READY) {
            continue;
        }
        link = open_link(&b->server, s);
        if (!link) continue;
        area = editor_window_area(ed, w);
        view_visible_range(&w->view, &b->doc, area.width, area.height, editor_columns(ed),
                           ed->soft_wrap, &from, &to);
        from = text_line_start(b->doc.text, from);
        for (k = 0; k < l->count && l->items[k].pos <= to; k++) {
            CodeLens *lens = &l->items[k];
            LensQuestion *slot;
            Status st;
            if (lens->pos < from || lens->title.len > 0 || lens->resolving || lens->failed) continue;
            slot = free_lens_slot(all);
            if (!slot) return;
            st = lsp_code_lens_resolve(&s->client, lens->json, on_lens_resolved, slot);
            if (st == CX_ERR_BUSY) return;
            if (st == CX_OK) {
                *slot = (LensQuestion){ed, s, b->id, link->version, lens->id, false};
                lens->resolving = true;
                continue;
            }
            lens->failed = true;
            log_write(&ed->log, LOG_WARN, "%s: could not ask for the command of a code lens: %s",
                      s->client.name, status_name(st));
        }
    }
}

// The server says its lenses may no longer hold: each document it gave
// lenses for is asked about again.
static void on_lenses_refresh(void *user, LspClient *c) {
    LanguageServer *s = user;
    Editor *ed = s->ed;
    isize i;
    log_write(&ed->log, LOG_DEBUG, "%s asked for code lenses to be asked for again", c->name);
    for (i = 0; i < ed->buffer_count; i++) {
        BufferServer *bs = &ed->buffers[i]->server;
        if (bs->lens_server == s) bs->lens_asked = false;
    }
    editor_wake(ed);
}

static void follow_symbol_picker(Editor *ed);
static void call_off_pulls(LanguageServers *all);

void language_servers_sync(Editor *ed) {
    LanguageServers *all = &ed->language_servers;
    bool used[LANGUAGE_SERVERS_MAX] = {false};
    isize i;
    if (!ed->loop || !ed->use_language_servers) return;
    follow_symbol_picker(ed);
    if (all->diagnostics_picker &&
        (ed->mode != MODE_PICKER || ed->picker.accept != all->diagnostics_picker)) {
        call_off_pulls(all);
        all->diagnostics_picker = NULL;
    }
    for (i = 0; i < ed->buffer_count; i++) {
        const BufferServer *bs = &ed->buffers[i]->server;
        isize k;
        sync_buffer(ed, ed->buffers[i]);
        for (k = 0; k < bs->count; k++) used[bs->links[k].server - all->items] = true;
    }
    sync_hints(ed);
    sync_pulls(ed);
    sync_tokens(ed);
    sync_lenses(ed);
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
    BufferServer *bs = &b->server;
    Str uri;
    isize i;
    bs->settled = false;
    // The servers must know the text before they hear it was saved; one that
    // cannot be told is sent it whole later (send_changes).
    if (!able_server(bs, CAN_ANY) || document_uri(&b->doc, ed->scratch, &uri) != CX_OK ||
        send_changes(ed, b, uri) != CX_OK) {
        arena_rewind(mark);
        return;
    }
    for (i = 0; i < bs->count; i++) {
        LanguageServer *s = bs->links[i].server;
        if (bs->links[i].opened == s->generation && s->client.state == LSP_READY) {
            Status ignored = lsp_did_save(&s->client, uri, b->doc.text);
            (void)ignored; // a server gone is found out elsewhere
        }
    }
    arena_rewind(mark);
}

void language_servers_closing(Editor *ed, Buffer *b) {
    ArenaMark mark = arena_mark(ed->scratch);
    BufferServer *bs = &b->server;
    Str uri;
    isize i;
    if (ed->language_servers.hints.ed && ed->language_servers.hints.buffer == b->id) {
        lsp_cancel(&ed->language_servers.hints.server->client, &ed->language_servers.hints);
        ed->language_servers.hints.ed = NULL;
    }
    for (i = 0; i < LANGUAGE_SERVERS_PULLS_MAX; i++) {
        PullQuestion *q = &ed->language_servers.pulls[i];
        if (q->ed && q->buffer == b->id) {
            lsp_cancel(&q->server->client, q);
            q->ed = NULL;
        }
    }
    call_off_tokens(&ed->language_servers, b->id, bs);
    semantic_tokens_forget(&b->doc.semantic_tokens);
    call_off_lenses(&ed->language_servers, b->id, &b->doc.code_lenses);
    code_lens_clear(&b->doc.code_lenses);
    if (able_server(bs, CAN_ANY) && document_uri(&b->doc, ed->scratch, &uri) == CX_OK) {
        for (i = 0; i < bs->count; i++) {
            LanguageServer *s = bs->links[i].server;
            if (bs->links[i].opened == s->generation && s->client.state == LSP_READY) {
                Status ignored = lsp_did_close(&s->client, uri); // a server gone is no matter
                (void)ignored;
            }
        }
    }
    *bs = (BufferServer){0};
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
    stop_hints(all);
    if (all->pull_timer) loop_timer_cancel(all->pull_timer);
    all->pull_timer = NULL;
    if (all->tokens_timer) loop_timer_cancel(all->tokens_timer);
    all->tokens_timer = NULL;
    if (all->lens_timer) loop_timer_cancel(all->lens_timer);
    all->lens_timer = NULL;
    for (i = 0; i < LANGUAGE_SERVERS_MAX; i++) {
        LanguageServer *s = &all->items[i];
        cancel_restart(s);
        lsp_client_destroy(&s->client);
        if (s->arena.base) arena_destroy(&s->arena);
        workspace_diagnostics_destroy(&s->closed);
    }
    // Decoding still going on is called off, and waited for: each record holds
    // a snapshot of a text, and is let go when its job has ended.
    for (i = 0; i < ed->buffer_count; i++) {
        BufferServer *bs = &ed->buffers[i]->server;
        if (bs->tokens_decode) job_cancel(bs->tokens_decode->job);
        bs->tokens_decode = NULL;
    }
    while (all->decodes_running > 0) loop_turn(ed->loop);
    if (all->places_arena.base) arena_destroy(&all->places_arena);
    if (all->save_arena.base) arena_destroy(&all->save_arena);
    rope_release(&all->completions.asked.text);
    if (all->completions.arena.base) arena_destroy(&all->completions.arena);
    if (all->format_arena.base) arena_destroy(&all->format_arena);
    if (all->code_actions.arena.base) arena_destroy(&all->code_actions.arena);
    *all = (LanguageServers){0};
}

// --- Commands ----------------------------------------------------------------------

// Whether the document being edited has servers; if not, says why.
static bool has_servers(Editor *ed) {
    Language *language = ed->doc->syntax.language;
    if (!ed->loop || !ed->use_language_servers) {
        editor_message(ed, true, "Language servers are not available here");
        return false;
    }
    if (!language || language->server_count == 0) {
        editor_message(ed, true, "No language server is set for %s",
                       language ? language->name : "this file");
        return false;
    }
    if (ed->buffer->server.count > 0) return true;
    if (ed->buffer->doc.path.len > 0) {
        editor_message(ed, true, "No language server is running for this file: :lsp-restart");
    } else {
        editor_message(ed, true, "%s has no file name for a language server to know it by",
                       language->name);
    }
    return false;
}

// The server of the document being edited to put a question to: the first of
// its servers, in the order its language names them, that is ready, has the
// document open and has the capability `can` (CAN(flag)). If none has, and
// one is not ready or does not have the document open yet, that is said and
// the answer is NULL; otherwise it is the first of them, whose refusal the
// question then says. NULL, having said why, if there are none.
static LanguageServer *current_server(Editor *ed, isize can) {
    const BufferServer *bs = &ed->buffer->server;
    LanguageServer *s, *waiting = NULL;
    Str name;
    isize i;
    if (!has_servers(ed)) return NULL;
    s = able_server(bs, can);
    for (i = 0; !s && !waiting && i < bs->count; i++) {
        LanguageServer *each = bs->links[i].server;
        if (each->client.state != LSP_READY || bs->links[i].opened != each->generation) {
            waiting = each;
        }
    }
    if (s || !waiting) return s ? s : able_server(bs, CAN_ANY);
    name = server_name(waiting);
    switch (waiting->client.state) {
    case LSP_READY:
        editor_message(ed, false, "%.*s has not been told of this file yet", (int)name.len,
                       (const char *)name.ptr);
        break;
    case LSP_STARTING:
        editor_message(ed, false, "%.*s is starting", (int)name.len, (const char *)name.ptr);
        break;
    case LSP_STOPPING:
    case LSP_STOPPED:
        editor_message(ed, true, "%.*s is not running: :lsp-restart starts it", (int)name.len,
                       (const char *)name.ptr);
        break;
    case LSP_FAILED: editor_message(ed, true, "%s", waiting->client.failure); break;
    }
    return NULL;
}

// The servers of the document being edited whose program is called `name`
// (server_name), or all of them if `name` is empty, into `out`, which has
// room for LANGUAGE_SERVERS_NAMED_MAX: how many. Says why if there are none.
static isize named_servers(Editor *ed, Str name, LanguageServer **out) {
    const BufferServer *bs = &ed->buffer->server;
    isize i, n = 0;
    if (!has_servers(ed)) return 0;
    for (i = 0; i < bs->count; i++) {
        LanguageServer *s = bs->links[i].server;
        if (name.len == 0 || str_eq(server_name(s), name)) out[n++] = s;
    }
    if (n == 0) {
        editor_message(ed, true, "No language server of this file is called %.*s", (int)name.len,
                       (const char *)name.ptr);
    }
    return n;
}

Status language_servers_restart(Editor *ed, Str name) {
    BufferServer *bs = &ed->buffer->server;
    LanguageServer *found[LANGUAGE_SERVERS_NAMED_MAX];
    isize n, i, started = 0;
    if (ed->loop && ed->use_language_servers && bs->language &&
        bs->count < bs->language->server_count) {
        // Some were given up for want of a place: a place is looked for
        // again, and each then started as any other is.
        find_servers(ed, ed->buffer);
    }
    n = named_servers(ed, name, found);
    for (i = 0; i < n; i++) {
        LanguageServer *s = found[i];
        cancel_restart(s);
        s->restarts = 0;
        lsp_client_destroy(&s->client);
        // Its documents are opened afresh, and their diagnostics dropped, at
        // the next frame: the new run is another generation. A failure to
        // start has been said.
        if (start(ed, s, true) == CX_OK) started++;
    }
    if (started == 1 && n == 1) {
        Str shown = server_name(found[0]);
        editor_message(ed, false, "Starting %.*s", (int)shown.len, (const char *)shown.ptr);
    } else if (started > 0 && started == n) {
        editor_message(ed, false, "Starting %d language servers", (int)started);
    }
    return CX_OK;
}

Status language_servers_stop(Editor *ed, Str name) {
    LanguageServer *found[LANGUAGE_SERVERS_NAMED_MAX];
    isize n = named_servers(ed, name, found), i, stopped = 0;
    Str shown = n > 0 ? server_name(found[0]) : (Str){0};
    for (i = 0; i < n; i++) {
        LanguageServer *s = found[i];
        cancel_restart(s);
        if (s->client.state == LSP_STOPPED || s->client.state == LSP_FAILED || s->start_failed) {
            continue;
        }
        lsp_client_stop(&s->client);
        stopped++;
        shown = server_name(s);
    }
    if (n == 1 && stopped == 0) {
        editor_message(ed, false, "%.*s is not running", (int)shown.len, (const char *)shown.ptr);
    } else if (n > 1 && stopped == 0) {
        editor_message(ed, false, "No language server of this file is running");
    } else if (stopped == 1) {
        editor_message(ed, false, "Stopping %.*s", (int)shown.len, (const char *)shown.ptr);
    } else if (stopped > 1) {
        editor_message(ed, false, "Stopping %d language servers", (int)stopped);
    }
    return CX_OK;
}

// Has server `s` run its command `name` with `arguments` (the text of a JSON
// array, or empty), as the person asked; a failure is said when it comes
// (on_command_done). CX_ERR_UNSUPPORTED if `s` does not list the command.
static Status run_workspace_command(Editor *ed, LanguageServer *s, Str name, Str arguments) {
    LanguageServers *all = &ed->language_servers;
    ServerQuestion *q = NULL;
    Status st = CX_ERR_BUSY;
    isize i;
    for (i = 0; i < LANGUAGE_SERVERS_QUESTIONS_MAX && !q; i++) {
        if (!all->questions[i].ed) q = &all->questions[i];
    }
    if (q) st = lsp_workspace_command(&s->client, name, arguments, on_command_done, q);
    if (st == CX_ERR_BUSY) {
        editor_message(ed, true, "%s has too many questions waiting", s->client.name);
        return CX_OK;
    }
    if (st == CX_ERR_INVALID_ARG) {
        editor_message(ed, true, "The arguments of a command are a JSON array: [1, \"two\"]");
        return CX_OK;
    }
    TRY(st);
    *q = (ServerQuestion){ed,
                          0,
                          s->client.encoding,
                          all->asked,
                          ed->window->id,
                          ed->buffer->id,
                          ed->doc->history.current,
                          ed->doc->history_drops,
                          cursor_pos(ed->doc->text, selection_primary(&ed->doc->selection)),
                          s};
    editor_message(ed, false, "Running %.*s", (int)name.len, (const char *)name.ptr);
    return CX_OK;
}

// Choosing a command of a server in the list of them: the `item->data`th
// of the commands of the document's servers, in order.
static Status accept_workspace_command(Editor *ed, const PickerItem *item) {
    const BufferServer *bs = &ed->buffer->server;
    isize i, at, n = 0;
    for (i = 0; i < bs->count; i++) {
        LanguageServer *s = bs->links[i].server;
        for (at = 0; at < s->client.commands_len; n++) {
            Str name = str_from_cstr(s->client.commands + at);
            if (n == item->data) return run_workspace_command(ed, s, name, (Str){0});
            at += name.len + 1;
        }
    }
    return CX_OK;
}

Status language_servers_workspace_command(Editor *ed, Str argument) {
    const BufferServer *bs = &ed->buffer->server;
    Str name = str_trim(argument), arguments = {0};
    isize i, at, space;
    if (!has_servers(ed)) return CX_OK;
    if (name.len == 0) {
        TRY(picker_begin(&ed->picker, "Server commands", accept_workspace_command));
        for (i = 0; i < bs->count; i++) {
            const LspClient *c = &bs->links[i].server->client;
            for (at = 0; at < c->commands_len; at += (isize)strlen(c->commands + at) + 1) {
                TRY(picker_add(&ed->picker, str_from_cstr(c->commands + at), ed->picker.count));
            }
        }
        return editor_open_picker(ed, "No language server of this file lists commands");
    }
    space = str_find(name, S(" "));
    if (space >= 0) {
        arguments = str_trim((Str){name.ptr + space, name.len - space});
        name.len = space;
    }
    for (i = 0; i < bs->count; i++) {
        Status st = run_workspace_command(ed, bs->links[i].server, name, arguments);
        if (st != CX_ERR_UNSUPPORTED) return st;
    }
    editor_message(ed, true, "No language server of this file lists the command %.*s",
                   (int)name.len, (const char *)name.ptr);
    return CX_OK;
}

// Empties `places`, for a new list of them with room for `count`, which the
// picker that offers them refers to until the next is begun.
static Status begin_places(LanguageServers *all, isize count) {
    all->places = NULL;
    all->place_count = all->place_cap = 0;
    if (!all->places_arena.base) TRY(arena_init(&all->places_arena, MB(16)));
    arena_reset(&all->places_arena);
    return array_reserve_raw(&all->places_arena, &all->places, 0, &all->place_cap,
                             count > 0 ? count : 1, sizeof *all->places);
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
    TRY(editor_select(ed, &where, 1, 0));
    editor_center_view(ed);
    return CX_OK;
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
    *out = (PickerPlace){0, {0}, -1, 0};
    if (item->data < 0 || item->data >= all->place_count) return CX_OK;
    out->path = all->places[item->data].path;
    out->line = all->places[item->data].position.line;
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
    done = begin_places(all, count);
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
    LanguageServer *s =
        current_server(ed, CAN(can_locate) + (isize)((usize)kind * sizeof(bool)));
    LanguageServers *all = &ed->language_servers;
    ServerQuestion *q = NULL;
    Buffer *b = ed->buffer;
    Range primary = selection_primary(&ed->doc->selection);
    LspPosition position;
    Str uri;
    Status st;
    isize i;

    if (!s) return CX_OK;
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
                          ed->doc->history.current, ed->doc->history_drops, 0, s};
    return CX_OK;
}

bool language_servers_can_locate(const Editor *ed, LspLocationKind kind) {
    return able_server(&ed->buffer->server,
                       CAN(can_locate) + (isize)((usize)kind * sizeof(bool))) != NULL;
}

bool language_servers_can_highlight(const Editor *ed) {
    return able_server(&ed->buffer->server, CAN(can_highlight)) != NULL;
}

Status language_servers_related(const CommandContext *cc) {
    Editor *ed = cc->ed;
    LanguageServers *all = &ed->language_servers;
    const Document *d = cc->doc;
    const Diagnostic *said = diagnostics_at(
        &d->diagnostics, cursor_pos(d->text, selection_primary(&d->selection)));
    isize i;

    if (!said || said->related_count == 0) {
        editor_message(ed, false, "No related places here");
        return CX_OK;
    }
    TRY(begin_places(all, said->related_count));
    for (i = 0; i < said->related_count; i++) {
        ServerPlace *place = &all->places[all->place_count];
        const LspLocation *at = &said->related[i].location;
        // A place that is not a file on this machine is passed over.
        if (lsp_uri_to_path(&all->places_arena, at->uri, &place->path) != CX_OK) continue;
        place->position = at->range.start;
        // The server that said it is still in its slot: its diagnostics go when it does.
        place->encoding = all->items[said->owner].client.encoding;
        all->place_count++;
    }
    if (all->place_count == 0) {
        editor_message(ed, false, "No related places on this machine");
        return CX_OK;
    }
    if (all->place_count == 1) return go_to_place(ed, &all->places[0]);
    return pick_place(ed, "Related information");
}

// Says that the server's answer to a question about symbols was an error.
static void symbols_failed(Editor *ed, Status st, Str error) {
    if (error.len == 0) error = str_from_cstr(status_name(st));
    editor_message(ed, true, "No symbols: %.*s", (int)error.len, (const char *)error.ptr);
    editor_wake(ed);
}

// The columns of the pickers of symbols: of a document, its line last; of
// the project, the symbol's file and line last.
static const PickerColumn SYMBOL_COLUMNS[] = {
    {"kind", false, false}, {"name", true, false}, {"container", true, false}, {"line", false, false}};
static const PickerColumn WORKSPACE_SYMBOL_COLUMNS[] = {
    {"kind", false, false}, {"name", true, false}, {"container", true, false}, {"path", true, true}};

// Makes the list of places that choosing a symbol goes to, and the picker's
// items for them: for `workspace`, replacing the items of the open picker of
// the project's symbols, and otherwise (the symbols of the document at path
// `document`) beginning a picker. Each item is the symbol's kind, its name,
// what holds it, and where: its line, and for the project its file,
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

    TRY(begin_places(all, count));
    TRY(str_copy(&all->places_arena, document, &here));
    if (workspace) {
        picker_clear_items(&ed->picker);
    } else {
        TRY(picker_begin(&ed->picker, "Symbols", accept_place));
        picker_set_columns(&ed->picker, SYMBOL_COLUMNS, (isize)ARRAY_COUNT(SYMBOL_COLUMNS));
        ed->picker.place = place_of_item;
    }
    strbuf_init(&line, ed->scratch);
    for (i = 0; i < count; i++) {
        const LspSymbol *symbol = &items[i];
        ServerPlace *place = &all->places[all->place_count];
        Str shown, fields[4];
        place->path = here;
        if (symbol->uri.len > 0 &&
            lsp_uri_to_path(&all->places_arena, symbol->uri, &place->path) != CX_OK) {
            continue;
        }
        place->position = symbol->range.start;
        place->encoding = q->encoding;
        strbuf_clear(&line);
        if (workspace) {
            if (!path_relative(place->path, cwd, &shown)) shown = place->path;
            TRY(strbuf_appendf(&line, "%.*s:", (int)shown.len, (const char *)shown.ptr));
        }
        TRY(strbuf_appendf(&line, "%d", (int)place->position.line + 1));
        fields[0] = str_from_cstr(lsp_symbol_kind_name(symbol->kind));
        fields[1] = symbol->name;
        fields[2] = symbol->container;
        fields[3] = strbuf_str(&line);
        TRY(picker_add_fields(&ed->picker, fields, (i64)all->place_count));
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

Status language_servers_document_symbols(const CommandContext *cc) {
    Editor *ed = cc->ed;
    LanguageServer *s = current_server(ed, CAN(can_document_symbols));
    LanguageServers *all = &ed->language_servers;
    ServerQuestion *q = NULL;
    Buffer *b = ed->buffer;
    Str uri;
    Status st;
    isize i;

    if (!s) return CX_OK;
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
                          ed->doc->history.current, ed->doc->history_drops, 0, s};
    return CX_OK;
}

// --- Call hierarchy ------------------------------------------------------------------

// The columns of the pickers of calls.
static const PickerColumn CALL_COLUMNS[] = {
    {"kind", false, false}, {"name", true, false}, {"detail", true, false}, {"path", true, true}};

// The calls the server says there are, offered in a picker in the window that
// asked: for incoming calls an item for each place one is made, for outgoing
// ones an item for each function called, at its name. A place in a file that
// is not on this machine is passed over.
static void on_calls(void *user, Status st, const LspCall *items, isize count, Str error) {
    ServerQuestion *slot = user;
    ServerQuestion q = *slot;
    Editor *ed = q.ed;
    LanguageServers *all = &ed->language_servers;
    bool incoming = all->calls_incoming;
    const char *what = incoming ? "incoming calls" : "outgoing calls";
    Str cwd = {0};
    Window *asker;
    ArenaMark mark;
    StrBuf line;
    isize i, k, total = 0;
    Status done, ignored;

    *slot = (ServerQuestion){0};
    if (st == CX_ERR_CANCELLED) return; // see on_places
    asker = still_asking(ed, &q);
    if (!asker) return;
    if (st != CX_OK) {
        if (error.len == 0) error = str_from_cstr(status_name(st));
        editor_message(ed, true, "No %s: %.*s", what, (int)error.len, (const char *)error.ptr);
        editor_wake(ed);
        return;
    }
    mark = arena_mark(ed->scratch);
    ignored = os_cwd(ed->scratch, &cwd); // without it, paths are shown whole
    (void)ignored;
    for (i = 0; i < count; i++) total += incoming ? items[i].range_count : 1;
    done = begin_places(all, total);
    if (done == CX_OK) done = editor_focus_window(ed, asker);
    if (done == CX_OK) {
        done = picker_begin(&ed->picker, incoming ? "Incoming calls" : "Outgoing calls",
                            accept_place);
    }
    if (done == CX_OK) {
        picker_set_columns(&ed->picker, CALL_COLUMNS, (isize)ARRAY_COUNT(CALL_COLUMNS));
        ed->picker.place = place_of_item;
    }
    strbuf_init(&line, ed->scratch);
    for (i = 0; i < count && done == CX_OK; i++) {
        const LspCallItem *item = &items[i].item;
        isize places = incoming ? items[i].range_count : 1;
        Str path, shown, fields[4];
        if (lsp_uri_to_path(&all->places_arena, item->uri, &path) != CX_OK) continue;
        if (!path_relative(path, cwd, &shown)) shown = path;
        for (k = 0; k < places && done == CX_OK; k++) {
            ServerPlace *place = &all->places[all->place_count];
            place->path = path;
            place->position = incoming ? items[i].ranges[k].start : item->selection.start;
            place->encoding = q.encoding;
            strbuf_clear(&line);
            done = strbuf_appendf(&line, "%.*s:%d", (int)shown.len, (const char *)shown.ptr,
                                  (int)place->position.line + 1);
            fields[0] = str_from_cstr(lsp_symbol_kind_name(item->kind));
            fields[1] = item->name;
            fields[2] = item->detail;
            fields[3] = strbuf_str(&line);
            if (done == CX_OK) done = picker_add_fields(&ed->picker, fields, (i64)all->place_count);
            all->place_count++;
        }
    }
    if (done == CX_OK && all->place_count == 0) {
        editor_message(ed, false, "No %s", what);
    } else if (done == CX_OK) {
        done = editor_open_picker(ed, NULL);
    }
    if (done != CX_OK) editor_message(ed, true, "Calls: %s", status_name(done));
    arena_rewind(mark);
    editor_wake(ed);
}

// The server's answer to what is at the cursor: the calls of the first item
// it names are asked about, in the same place for a question, which is still
// the last asked.
static void on_call_item(void *user, Status st, const LspCall *items, isize count, Str error) {
    ServerQuestion *slot = user;
    ServerQuestion q = *slot;
    Editor *ed = q.ed;
    LanguageServer *s = q.server;
    Status asked;

    *slot = (ServerQuestion){0};
    if (st == CX_ERR_CANCELLED || !still_asking(ed, &q)) return;
    if (st != CX_OK) {
        if (error.len == 0) error = str_from_cstr(status_name(st));
        editor_message(ed, true, "No calls: %.*s", (int)error.len, (const char *)error.ptr);
    } else if (count == 0) {
        editor_message(ed, false, "No function or method here");
    } else {
        asked = lsp_calls(&s->client, items[0].item.json, ed->language_servers.calls_incoming,
                          on_calls, slot);
        if (asked == CX_OK) {
            *slot = q;
        } else {
            editor_message(ed, true, "Calls: %s", status_name(asked));
        }
    }
    editor_wake(ed);
}

Status language_servers_calls(Editor *ed, bool incoming) {
    LanguageServer *s = current_server(ed, CAN(can_call_hierarchy));
    LanguageServers *all = &ed->language_servers;
    ServerQuestion *q = NULL;
    Buffer *b = ed->buffer;
    Range primary = selection_primary(&ed->doc->selection);
    LspPosition position;
    Str uri;
    Status st;
    isize i;

    if (!s) return CX_OK;
    for (i = 0; i < LANGUAGE_SERVERS_QUESTIONS_MAX && !q; i++) {
        if (!all->questions[i].ed) q = &all->questions[i];
    }
    TRY(document_uri(ed->doc, ed->scratch, &uri));
    TRY(send_changes(ed, b, uri));
    position =
        lsp_position_at(ed->doc->text, cursor_pos(ed->doc->text, primary), s->client.encoding);
    st = q ? lsp_prepare_calls(&s->client, uri, position, on_call_item, q) : CX_ERR_BUSY;
    if (st == CX_ERR_UNSUPPORTED) {
        editor_message(ed, true, "%s cannot find calls", s->client.name);
        return CX_OK;
    }
    if (st == CX_ERR_BUSY) {
        editor_message(ed, true, "%s has too many questions waiting", s->client.name);
        return CX_OK;
    }
    TRY(st);
    *q = (ServerQuestion){ed, 0, s->client.encoding, ++all->asked, ed->window->id, b->id,
                          ed->doc->history.current, ed->doc->history_drops, 0, s};
    all->calls_incoming = incoming;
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

Status language_servers_workspace_symbols(const CommandContext *cc) {
    Editor *ed = cc->ed;
    LanguageServer *s = current_server(ed, CAN(can_workspace_symbols));
    LanguageServers *all = &ed->language_servers;

    if (!s) return CX_OK;
    if (!s->client.can_workspace_symbols) {
        editor_message(ed, true, "%s cannot find symbols in the project", s->client.name);
        return CX_OK;
    }
    call_off_symbols(all);
    TRY(picker_begin(&ed->picker, "Workspace symbols", accept_workspace_symbol));
    picker_set_columns(&ed->picker, WORKSPACE_SYMBOL_COLUMNS,
                       (isize)ARRAY_COUNT(WORKSPACE_SYMBOL_COLUMNS));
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
// changed asks nothing. A word starting with `%` and what follows it are the
// picker's own filter on a column (picker.h), and are not sent.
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
    for (i = 0; i < query.len; i++) {
        if (query.ptr[i] == '%' && (i == 0 || query.ptr[i - 1] == ' ')) query.len = i;
    }
    if (all->symbol_asked && str_eq(query, (Str){all->symbol_query, all->symbol_query_len})) return;
    if (s->client.state != LSP_READY || !open_link(&ed->buffer->server, s)) return;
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
        *q = (ServerQuestion){ed,
                              0,
                              s->client.encoding,
                              ++all->asked,
                              ed->window->id,
                              ed->buffer->id,
                              ed->doc->history.current,
                              ed->doc->history_drops,
                              0,
                              s};
        all->symbol_waiting = q;
    }
}

// --- Diagnostics of files not open ------------------------------------------------

// The questions about what is wrong across the project are no more wanted:
// each server asked is told.
static void call_off_pulls(LanguageServers *all) {
    isize i;
    for (i = 0; i < LANGUAGE_SERVERS_MAX; i++) {
        LanguageServer *s = &all->items[i];
        if (s->pulling) lsp_cancel(&s->client, s);
        s->pulling = false;
    }
}

// Adds to the picker of every diagnostic an item for each diagnostic `s` has
// said `file` has, in its columns (path:line:column, severity, message), and
// its place to `places`. Uses the scratch arena.
static Status list_closed_file(Editor *ed, const LanguageServer *s, const WorkspaceFile *file) {
    LanguageServers *all = &ed->language_servers;
    Str path, shown;
    StrBuf where, message;
    isize i;
    TRY(str_copy(&all->places_arena, file->path, &path));
    shown = editor_display_path(ed, path);
    strbuf_init(&where, ed->scratch);
    strbuf_init(&message, ed->scratch);
    for (i = 0; i < file->count; i++) {
        const WorkspaceDiagnostic *said = &file->items[i];
        ServerPlace place = {path, said->range.start, s->client.encoding};
        Str fields[3];
        strbuf_clear(&where);
        strbuf_clear(&message);
        TRY(strbuf_appendf(&where, "%.*s:%d:%d", (int)shown.len, (const char *)shown.ptr,
                           (int)said->range.start.line + 1, (int)said->range.start.character + 1));
        TRY(strbuf_append(&message, said->message));
        if (said->code.len > 0) {
            TRY(strbuf_appendf(&message, " [%.*s]", (int)said->code.len,
                               (const char *)said->code.ptr));
        }
        fields[0] = strbuf_str(&where);
        fields[1] = str_from_cstr(diagnostics_severity_name(severity_from(said->severity)));
        fields[2] = strbuf_str(&message);
        TRY(array_push_raw(&all->places_arena, &all->places, &all->place_count, &all->place_cap,
                           &place, sizeof place));
        TRY(picker_add_fields(&ed->picker, fields, -(i64)all->place_count));
    }
    return CX_OK;
}

// A server's answer to what is wrong across its project: each report on a
// file that is not open in it is kept, and while the picker of every
// diagnostic is open, a file that was not kept before is added to it. A
// report on a file that is open in it is passed over: its document has what
// the server says of it.
static void on_pulled(void *user, Status st, const LspDocumentDiagnostics *documents,
                      isize count, Str error) {
    LanguageServer *s = user;
    Editor *ed = s->ed;
    LanguageServers *all = &ed->language_servers;
    bool listing = ed->mode == MODE_PICKER && all->diagnostics_picker &&
                   ed->picker.accept == all->diagnostics_picker;
    ArenaMark mark;
    Str *open, rest;
    isize open_count = 0, i, k;
    Status done = CX_OK;

    s->pulling = false;
    if (st == CX_ERR_CANCELLED || all->quitting) return;
    if (st != CX_OK) {
        if (error.len == 0) error = str_from_cstr(status_name(st));
        log_write(&ed->log, LOG_WARN, "%s did not say what is wrong across the project: %.*s",
                  s->client.name, (int)error.len, (const char *)error.ptr);
        return;
    }
    mark = arena_mark(ed->scratch);
    open = ARENA_ARRAY(ed->scratch, Str, ed->buffer_count);
    if (!open) done = CX_ERR_OOM;
    for (i = 0; open && i < ed->buffer_count; i++) {
        Buffer *b = ed->buffers[i];
        Str *full = &open[open_count];
        if (open_link(&b->server, s) &&
            os_full_path(ed->scratch, b->doc.path, full) == CX_OK &&
            path_normalize(ed->scratch, *full, full) == CX_OK) {
            open_count++;
        }
    }
    for (i = 0; done == CX_OK && i < count; i++) {
        const LspDocumentDiagnostics *report = &documents[i];
        bool listed, is_open = false;
        Str path;
        Status kept;
        if (lsp_uri_to_path(ed->scratch, report->uri, &path) != CX_OK ||
            path_normalize(ed->scratch, path, &path) != CX_OK) {
            continue;
        }
        for (k = 0; k < open_count && !is_open; k++) {
            is_open = path_relative(open[k], path, &rest) && str_eq(rest, S("."));
        }
        if (is_open) continue;
        listed = workspace_diagnostics_find(&s->closed, path) != NULL;
        kept = workspace_diagnostics_set(&s->closed, path, report->items, report->count);
        if (kept != CX_OK) {
            log_write(&ed->log, LOG_WARN, "%s: what it says of %.*s is not kept: %s",
                      s->client.name, (int)path.len, (const char *)path.ptr, status_name(kept));
        } else if (listing && !listed && report->count > 0) {
            done = list_closed_file(ed, s, workspace_diagnostics_find(&s->closed, path));
        }
    }
    if (done != CX_OK) editor_message(ed, true, "Workspace diagnostics: %s", status_name(done));
    arena_rewind(mark);
    editor_wake(ed);
}

Status language_servers_list_closed(Editor *ed, PickerAcceptFn accept, bool *out_asked) {
    LanguageServers *all = &ed->language_servers;
    isize i, k;
    *out_asked = false;
    call_off_pulls(all);
    all->diagnostics_picker = accept;
    TRY(begin_places(all, 0));
    for (i = 0; i < LANGUAGE_SERVERS_MAX; i++) {
        LanguageServer *s = &all->items[i];
        Status st;
        for (k = 0; k < s->closed.count; k++) TRY(list_closed_file(ed, s, &s->closed.files[k]));
        if (s->client.state != LSP_READY || !s->client.can_workspace_diagnostics) continue;
        st = lsp_workspace_diagnostics(&s->client, on_pulled, s);
        if (st == CX_OK) {
            s->pulling = true;
            *out_asked = true;
        } else {
            log_write(&ed->log, LOG_WARN, "%s was not asked what is wrong across the project: %s",
                      s->client.name, status_name(st));
        }
    }
    return CX_OK;
}

Status language_servers_go_to_closed(Editor *ed, const PickerItem *item) {
    const LanguageServers *all = &ed->language_servers;
    isize at = (isize)(-1 - item->data);
    if (at >= all->place_count) return CX_OK; // another list of places has replaced them
    return go_to_place(ed, &all->places[at]);
}

Status language_servers_closed_place(Editor *ed, const PickerItem *item, PickerPlace *out) {
    const LanguageServers *all = &ed->language_servers;
    isize at = (isize)(-1 - item->data);
    *out = (PickerPlace){0, {0}, -1, 0};
    if (at >= all->place_count) return CX_OK;
    out->path = all->places[at].path;
    out->line = all->places[at].position.line;
    return CX_OK;
}

// Trims leading and trailing whitespace from `doc->text`, shifting and
// clamping `doc->spans` to match and dropping any that become empty.
static void trim_markdown_doc(MarkdownDoc *doc) {
    Str trimmed = str_trim(doc->text);
    isize lead = trimmed.len > 0 ? (isize)(trimmed.ptr - doc->text.ptr) : doc->text.len;
    isize i, kept = 0;
    for (i = 0; i < doc->span_count; i++) {
        isize from = num_max(0, doc->spans[i].from - lead);
        isize to = num_min(trimmed.len, doc->spans[i].to - lead);
        if (to <= from) continue;
        doc->spans[kept++] = (MarkdownSpan){from, to, doc->spans[i].kind};
    }
    doc->text = trimmed;
    doc->span_count = kept;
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
    if (st == CX_OK && markdown) {
        MarkdownDoc md = {0};
        st = markdown_parse(ed->scratch, text, &md);
        if (st == CX_OK) {
            trim_markdown_doc(&md);
            if (md.text.len == 0) {
                editor_message(ed, false, "No hover information here");
            } else {
                st = popup_show_styled(ed, md.text, md.spans, md.span_count);
            }
        }
    } else if (st == CX_OK) {
        text = str_trim(text);
        if (text.len == 0) {
            editor_message(ed, false, "No hover information here");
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

Status language_servers_hover(const CommandContext *cc) {
    Editor *ed = cc->ed;
    LanguageServer *s = current_server(ed, CAN(can_hover));
    LanguageServers *all = &ed->language_servers;
    ServerQuestion *q = NULL;
    Buffer *b = ed->buffer;
    isize at = cursor_pos(ed->doc->text, selection_primary(&ed->doc->selection)), i;
    Str uri;
    Status st;

    if (!s) return CX_OK;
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
                          ed->doc->history.current, ed->doc->history_drops, at, s};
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
        lsp_cancel(&t->question.server->client, t);
        rope_release(&t->text);
        *t = (TypingQuestion){0};
    }
}

// Shows what is said of the completion `item` (its literal detail, then its
// documentation, parsed and styled when Markdown) in the popup beside the menu,
// in place of what was there; nothing if nothing is said.
static Status show_documentation(Editor *ed, const LspCompletionItem *item) {
    ArenaMark mark = arena_mark(ed->scratch);
    Str detail = str_trim(item->detail);
    Str doc = item->documentation;
    MarkdownDoc md = {0};
    StrBuf text;
    Status st = CX_OK;
    popup_hide(ed);
    if (detail.len > 0) {
        st = text_convert_line_breaks(ed->scratch, detail, TEXT_LINE_ENDING_LF, &detail);
    }
    if (st == CX_OK && item->markdown) {
        st = markdown_parse(ed->scratch, doc, &md);
        if (st == CX_OK) {
            trim_markdown_doc(&md);
            doc = md.text;
        }
    } else if (st == CX_OK) {
        doc = str_trim(doc);
    }
    strbuf_init(&text, ed->scratch);
    if (st == CX_OK) st = strbuf_append(&text, detail);
    if (st == CX_OK && text.len > 0 && doc.len > 0) st = strbuf_append(&text, S("\n\n"));
    if (st == CX_OK && item->markdown && md.span_count > 0) {
        isize shift = text.len, i;
        for (i = 0; i < md.span_count; i++) {
            md.spans[i].from += shift;
            md.spans[i].to += shift;
        }
    }
    if (st == CX_OK) st = strbuf_append(&text, doc);
    if (st == CX_OK && text.len > 0) {
        st = item->markdown && md.span_count > 0
                 ? popup_show_styled(ed, strbuf_str(&text), md.spans, md.span_count)
                 : popup_show(ed, strbuf_str(&text));
    }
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
    LanguageServer *s = sc->asked.question.server;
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
    t->question = (ServerQuestion){ed,
                                   0,
                                   s->client.encoding,
                                   all->asked,
                                   ed->window->id,
                                   ed->buffer->id,
                                   d->history.current,
                                   d->history_drops,
                                   selection_primary(&d->selection).head,
                                   s};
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
                                   d->history.current, d->history_drops, cursor, s};
    t->from = text_word_start(d->text, cursor);
    t->text = rope_retain(d->text);
    t->invoked = invoked;
    return CX_OK;
}

Status language_servers_complete(const CommandContext *cc) {
    Editor *ed = cc->ed;
    LanguageServer *s;
    Status st;
    if (ed->mode != MODE_INSERT) {
        editor_message(ed, false, "Completions are offered in insert mode");
        return CX_OK;
    }
    s = current_server(ed, CAN(can_complete));
    if (!s) return CX_OK;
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
            editor_message(ed, true, "Not saved: '%.*s' is not shown any more", (int)name.len,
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

// Why the answer of `s` to a question to format a document brings no edits,
// if `st` says it does not, with the server's own words `error` if it gave
// any: into `reason` (`cap` bytes), which is left as it is if `st` is CX_OK.
static void formatting_failed(const LanguageServer *s, Status st, Str error, char *reason,
                              usize cap) {
    if (st == CX_ERR_CANCELLED) {
        snprintf(reason, cap, "the language server stopped");
    } else if (st == CX_ERR_TIMEOUT) {
        snprintf(reason, cap, "%s did not answer in time", s->client.name);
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
    formatting_failed(q.server, st, error, reason, sizeof reason);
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
            if (!open_link(other, q.server)) continue;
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

// Asks `s`, a server of `b`, to format its document, for a save (which waits
// for the answer, and for no longer than LANGUAGE_SERVERS_SAVE_WAIT_MS) or
// not. CX_OK if it was asked; CX_ERR_BUSY if too many questions are waiting;
// another status if it could not be asked. The server must be ready and
// have the document open.
static Status ask_format(Editor *ed, Buffer *b, LanguageServer *s, bool for_save) {
    LanguageServers *all = &ed->language_servers;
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
                          0,
                          s};
    if (for_save) all->save_question = q;
    return CX_OK;
}

Status language_servers_format(Editor *ed) {
    LanguageServer *s = current_server(ed, CAN(can_format));
    Status st;

    if (!s) return CX_OK;
    st = ask_format(ed, ed->buffer, s, false);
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

static void on_selection_formatted(void *user, Status st, const LspEdit *items, isize count,
                                   Str error);

// Gives up on the selections being formatted: the questions still waiting
// are called off at the server, and those not yet asked never are.
static void format_give_up(LanguageServers *all) {
    isize i;
    for (i = 0; i < LANGUAGE_SERVERS_QUESTIONS_MAX; i++) {
        ServerQuestion *q = &all->questions[i];
        if (!q->ed || q->sequence != all->format_sequence) continue;
        lsp_cancel(&all->format_server->client, q);
        *q = (ServerQuestion){0};
    }
    all->format_sequence = 0;
    all->format_waiting = 0;
}

// Asks about the next of the selections being formatted, in a free slot of
// `questions`; CX_ERR_BUSY if there is none or the server has no room for
// another.
static Status format_ask_next(LanguageServers *all) {
    ServerQuestion *q = NULL;
    isize i;
    Status st;
    for (i = 0; i < LANGUAGE_SERVERS_QUESTIONS_MAX && !q; i++) {
        if (!all->questions[i].ed) q = &all->questions[i];
    }
    if (!q) return CX_ERR_BUSY;
    st = lsp_format(&all->format_server->client, all->format_uri,
                    &all->format_ranges[all->format_next], all->format_tab_size,
                    all->format_spaces, 0, on_selection_formatted, q);
    if (st != CX_OK) return st;
    *q = all->format_question;
    all->format_next++;
    return CX_OK;
}

// The answer to the question to format one of the selections. Its edits are
// kept until every selection's answer is in, and then made with theirs; an
// answer that is an error, or no longer wanted (still_asking), gives up on
// them all. Each answer makes room for the next question, if some of the
// selections are still to be asked about. Questions that time out together
// are answered one after the other: the first to give up on the group has
// freed the slots of the rest, which are then told of nothing.
static void on_selection_formatted(void *user, Status st, const LspEdit *items, isize count,
                                   Str error) {
    ServerQuestion *slot = user;
    ServerQuestion q = *slot;
    Editor *ed = q.ed;
    LanguageServers *all;
    Window *asker;
    char reason[96] = "";
    Status done = CX_OK;
    isize i;

    if (!ed) return;
    all = &ed->language_servers;
    *slot = (ServerQuestion){0};
    if (st == CX_ERR_CANCELLED || q.sequence != all->format_sequence) return;
    asker = still_asking(ed, &q);
    if (!asker) {
        format_give_up(all);
        return;
    }
    formatting_failed(q.server, st, error, reason, sizeof reason);
    for (i = 0; !reason[0] && done == CX_OK && i < count; i++) {
        LspEdit edit = {items[i].range, {0}};
        done = str_copy(&all->format_arena, items[i].text, &edit.text);
        if (done == CX_OK) done = ARRAY_PUSH(&all->format_arena, &all->format_edits, &edit);
    }
    if (done != CX_OK) snprintf(reason, sizeof reason, "%s", status_name(done));
    if (!reason[0] && --all->format_waiting > 0) {
        if (all->format_next < all->format_count) done = format_ask_next(all);
        if (done == CX_OK) return;
        snprintf(reason, sizeof reason, "%s", status_name(done));
    }
    format_give_up(all);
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

Status language_servers_format_selections(const CommandContext *cc) {
    Editor *ed = cc->ed;
    LanguageServer *s = current_server(ed, CAN(can_format_range));
    LanguageServers *all = &ed->language_servers;
    const Selection *selection = &cc->doc->selection;
    Buffer *b = ed->buffer;
    Rope text = ed->doc->text;
    isize i;
    Str uri;
    Status st = CX_OK;

    if (!s) return CX_OK;
    if (!s->client.can_format_range) {
        editor_message(ed, true, "%s cannot format a selection", s->client.name);
        return CX_OK;
    }
    if (all->format_sequence != 0) format_give_up(all);
    if (!all->format_arena.base) TRY(arena_init(&all->format_arena, MB(16)));
    arena_reset(&all->format_arena);
    all->format_edits.items = NULL;
    all->format_edits.len = 0;
    all->format_edits.cap = 0;
    all->format_ranges = ARENA_ARRAY(&all->format_arena, LspRange, selection->len);
    if (!all->format_ranges) return CX_ERR_OOM;
    TRY(document_uri(ed->doc, ed->scratch, &uri));
    TRY(str_copy(&all->format_arena, uri, &all->format_uri));
    TRY(send_changes(ed, b, uri));
    for (i = 0; i < selection->len; i++) {
        Range r = selection->items[i];
        all->format_ranges[i] = (LspRange){lsp_position_at(text, range_from(r), s->client.encoding),
                                           lsp_position_at(text, range_to(r), s->client.encoding)};
    }
    all->format_server = s;
    all->format_count = selection->len;
    all->format_next = 0;
    all->format_waiting = selection->len;
    all->format_tab_size = editor_buffer_indent_width(ed, b);
    all->format_spaces = editor_buffer_indent(ed, b) != 0;
    all->format_sequence = ++all->asked;
    all->format_question = (ServerQuestion){ed,
                                            0,
                                            s->client.encoding,
                                            all->format_sequence,
                                            ed->window->id,
                                            b->id,
                                            ed->doc->history.current,
                                            ed->doc->history_drops,
                                            0,
                                            s};
    while (st == CX_OK && all->format_next < all->format_count) st = format_ask_next(all);
    if (st == CX_ERR_BUSY && all->format_next > 0) return CX_OK;
    if (st == CX_OK) return CX_OK;
    format_give_up(all);
    if (st != CX_ERR_BUSY) return st;
    editor_message(ed, true, "%s has too many questions waiting", s->client.name);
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
    LanguageServer *s = current_server(ed, CAN(can_highlight));
    LanguageServers *all = &ed->language_servers;
    ServerQuestion *q = NULL;
    Buffer *b = ed->buffer;
    isize at = cursor_pos(ed->doc->text, selection_primary(&ed->doc->selection)), i;
    Str uri;
    Status st;

    if (!s) return CX_OK;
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
                          ed->doc->history.current, ed->doc->history_drops, at, s};
    return CX_OK;
}

// The server a save of `b` should first have format the document, if it
// should: the language's word on it, or the setting's, a server of it able
// to, the document having changes, and no earlier save having seen to it
// already. NULL if none.
static LanguageServer *format_on_save_by(const Editor *ed, const Buffer *b) {
    const BufferServer *bs = &b->server;
    const Document *d = &b->doc;
    const Language *language = bs->language;
    LanguageServer *s = able_server(bs, CAN(can_format));
    bool on = language && language->format_on_save != LANGUAGE_SWITCH_UNSET
                  ? language->format_on_save == LANGUAGE_SWITCH_ON
                  : ed->format_on_save;
    if (!on || !s || d->read_only || !document_is_modified(d) ||
        (bs->settled && bs->settled_revision == d->history.current &&
         bs->settled_drops == d->history_drops)) {
        return NULL;
    }
    return s;
}

bool language_servers_save_wait(Editor *ed, Str line, bool all_buffers) {
    LanguageServers *all = &ed->language_servers;
    isize i;

    if (!ed->loop || !ed->use_language_servers || all->quitting) return false;
    for (i = 0; i < ed->buffer_count; i++) {
        Buffer *b = ed->buffers[i];
        LanguageServer *s = all_buffers || b == ed->buffer ? format_on_save_by(ed, b) : NULL;
        Status st = CX_OK;
        if (!s) continue;
        if (all->save_waiting) {
            editor_message(ed, true, "A save is already waiting for the language server");
            return true;
        }
        if (!all->save_arena.base) st = arena_init(&all->save_arena, KB(64));
        if (st == CX_OK) {
            arena_reset(&all->save_arena);
            st = str_copy(&all->save_arena, line, &all->save_line);
        }
        if (st == CX_OK) st = ask_format(ed, b, s, true);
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

// Asks `s`, a server of the document being edited, what call the cursor is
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
        const ServerLink *link;
        Str path = {0}, shown;
        if (lsp_uri_to_path(ed->scratch, de->uri, &path) != CX_OK) {
            st = ERR(err, CX_ERR_INVALID_ARG, "%.*s is not a file here", (int)de->uri.len,
                     (const char *)de->uri.ptr);
            break;
        }
        shown = editor_display_path(ed, path);
        b = editor_buffer_for_path(ed, path);
        link = b ? open_link(&b->server, s) : NULL;
        if (de->version != LSP_VERSION_UNKNOWN && (!link || de->version > link->version)) {
            st = ERR(err, CX_ERR_INVALID_ARG,
                     "an edit is for a version of '%.*s' it was not told of", (int)shown.len,
                     (const char *)shown.ptr);
            break;
        }
        if (de->version != LSP_VERSION_UNKNOWN &&
            (de->version < link->version || b->doc.has_untold)) {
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
            ERR(err, st, "its edits to '%.*s' overlap", (int)shown.len, (const char *)shown.ptr);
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

Status language_servers_rename_symbol(const CommandContext *cc) {
    Editor *ed = cc->ed;
    LanguageServer *s = current_server(ed, CAN(can_rename));
    LanguageServers *all = &ed->language_servers;
    ServerQuestion *q = NULL;
    Buffer *b = ed->buffer;
    isize at = cursor_pos(ed->doc->text, selection_primary(&ed->doc->selection)), i;
    Str uri;
    Status st;

    if (!s) return CX_OK;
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
                          ed->doc->history.current, ed->doc->history_drops, at, s};
    return CX_OK;
}

static void on_renamed(void *user, Status st, const LspWorkspaceEdit *edit, Str error) {
    ServerQuestion *slot = user;
    ServerQuestion q = *slot;
    Editor *ed = q.ed;
    Err err;

    *slot = (ServerQuestion){0};
    if (st == CX_ERR_CANCELLED) return; // see on_places
    if (!still_asking(ed, &q)) return;
    editor_wake(ed);
    // Said in the message line, which is all there is to do with it.
    st = apply_workspace_edit(ed, q.server, st, edit, error, "Rename", &err);
    (void)st;
}

Status language_servers_rename(Editor *ed, Str name) {
    LanguageServer *s = current_server(ed, CAN(can_rename));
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
                          ed->doc->history.current, ed->doc->history_drops, 0, s};
    return CX_OK;
}

Status language_servers_signature_help(const CommandContext *cc) {
    Editor *ed = cc->ed;
    LanguageServer *s = current_server(ed, CAN(can_signature));
    if (!s) return CX_OK;
    if (ed->mode != MODE_INSERT) {
        editor_message(ed, true, "Signature help is shown while typing, in insert mode");
        return CX_OK;
    }
    return ask_signature(ed, s, false);
}

Status language_servers_typed(Editor *ed, u32 codepoint) {
    const ServerCompletions *sc = &ed->language_servers.completions;
    LanguageServer *s = able_server(&ed->buffer->server, CAN(can_signature));
    const Document *d = ed->doc;
    isize cursor = selection_primary(&d->selection).head;
    u8 buf[LSP_TRIGGER_BYTES];
    Str before, trigger = {0};
    bool signature = false;
    Status st;
    i32 i;
    if (ed->mode != MODE_INSERT) return CX_OK;
    for (i = 0; s && i < s->client.signature_trigger_count; i++) {
        signature = signature || s->client.signature_triggers[i] == codepoint;
    }
    if (signature) TRY(ask_signature(ed, s, true));
    s = able_server(&ed->buffer->server, CAN(can_complete));
    if (!s) return CX_OK;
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

// The answer to a request to run a command (of a code action, of a code lens,
// or one named). Only a failure is worth saying: what the command does, it
// does by asking for edits (on_apply_edit).
static void on_command_done(void *user, Status st, Str error) {
    ServerQuestion *slot = user;
    Editor *ed = slot->ed;
    *slot = (ServerQuestion){0};
    if (st == CX_OK || st == CX_ERR_CANCELLED) return;
    if (error.len == 0) error = str_from_cstr(status_name(st));
    editor_message(ed, true, "Command failed: %.*s", (int)error.len, (const char *)error.ptr);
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
                          cursor_pos(ed->doc->text, selection_primary(&ed->doc->selection)),
                          s};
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
    Status done;
    (void)count;
    *slot = (ServerQuestion){0};
    if (st == CX_ERR_CANCELLED || still_asking(ed, &q) != ed->window ||
        cursor_pos(d->text, selection_primary(&d->selection)) != q.cursor) {
        return;
    }
    editor_wake(ed);
    if (st != CX_OK) {
        if (error.len == 0) error = str_from_cstr(status_name(st));
        editor_message(ed, true, "Code action: %.*s", (int)error.len, (const char *)error.ptr);
        return;
    }
    done = run_code_action(ed, q.server, &items[0], false);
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
    LanguageServer *s = q.server;
    Status done = CX_OK;
    isize i;

    *slot = (ServerQuestion){0};
    if (st == CX_ERR_CANCELLED || still_asking(ed, &q) != ed->window ||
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

Status language_servers_code_actions(const CommandContext *cc) {
    Editor *ed = cc->ed;
    LanguageServer *s = current_server(ed, CAN(can_code_action));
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
        // This server's, overlapping: the same start, or each ends after the
        // other starts.
        if (item->owner != owner_of(s) ||
            (item->from != from && (to <= item->from || item->to <= from))) {
            continue;
        }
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
    *q = (ServerQuestion){ed,
                          0,
                          encoding,
                          ++all->asked,
                          ed->window->id,
                          b->id,
                          d->history.current,
                          d->history_drops,
                          cursor_pos(d->text, primary),
                          s};
    return CX_OK;
}

// --- Code lens commands -------------------------------------------------------------

// An item of a picker of code lenses holds the id of its buffer above, and
// the id of its lens below (CodeLens.id), which an edit or a new answer may
// have dropped while the picker was open.
static CodeLens *picked_lens(Editor *ed, const PickerItem *item, Buffer **out_buffer) {
    Buffer *b = editor_buffer_by_id(ed, (i32)((u64)item->data >> 32));
    *out_buffer = b;
    return b ? code_lens_find(&b->doc.code_lenses, (u32)((u64)item->data & UINT32_MAX)) : NULL;
}

static Status accept_lens(Editor *ed, const PickerItem *item) {
    Buffer *b;
    CodeLens *lens = picked_lens(ed, item, &b);
    if (!lens) {
        editor_message(ed, true, "That code lens has gone since");
        return CX_OK;
    }
    return run_lens(ed, b, lens);
}

static Status place_of_lens(Editor *ed, const PickerItem *item, PickerPlace *out) {
    Buffer *b;
    const CodeLens *lens = picked_lens(ed, item, &b);
    *out = (PickerPlace){0, {0}, -1, 0};
    if (!lens) return CX_OK;
    out->buffer_id = b->id;
    out->line = rope_byte_to_line(b->doc.text, lens->pos);
    return CX_OK;
}

// Offers the code lenses of the document being edited in a picker, those on
// line `line` only if it is 0 or more: its line and its title, or that it has
// none yet. Choosing one runs it.
static Status open_lens_picker(Editor *ed, isize line) {
    static const PickerColumn COLUMNS[] = {{"line", false, false}, {"lens", true, false}};
    const Buffer *b = ed->buffer;
    const CodeLenses *l = &b->doc.code_lenses;
    isize i;
    TRY(picker_begin(&ed->picker, "Code lenses", accept_lens));
    picker_set_columns(&ed->picker, COLUMNS, (isize)ARRAY_COUNT(COLUMNS));
    ed->picker.place = place_of_lens;
    ed->picker.no_place = true;
    for (i = 0; i < l->count; i++) {
        const CodeLens *lens = &l->items[i];
        isize at = rope_byte_to_line(b->doc.text, lens->pos);
        u8 digits[NUMBER_FORMAT_MAX];
        Str fields[2];
        if (line >= 0 && at != line) continue;
        fields[0] = (Str){digits, number_format_i64(at + 1, digits)};
        fields[1] = lens->title.len > 0 ? lens->title : S("(not resolved yet)");
        TRY(picker_add_fields(&ed->picker, fields,
                              (i64)((u64)(u32)b->id << 32 | (u64)lens->id)));
    }
    return editor_open_picker(ed, "The language server gives no code lenses for this file");
}

// Whether lenses can be had for the document being edited; if not, says why.
static bool lenses_on(Editor *ed) {
    if (!has_servers(ed)) return false;
    if (!ed->code_lens) {
        editor_message(ed, true, "Code lenses are off: :set code-lens true");
        return false;
    }
    return true;
}

Status language_servers_code_lens(const CommandContext *cc) {
    Editor *ed = cc->ed;
    const Document *d = cc->doc;
    const CodeLenses *l = &d->code_lenses;
    isize line = rope_byte_to_line(d->text, cursor_pos(d->text, selection_primary(&d->selection)));
    CodeLens *found = NULL;
    isize i, n = 0;
    if (!lenses_on(ed)) return CX_OK;
    for (i = 0; i < l->count; i++) {
        if (rope_byte_to_line(d->text, l->items[i].pos) != line) continue;
        if (!found) found = &l->items[i];
        n++;
    }
    if (n == 0) {
        editor_message(ed, false, "No code lens on this line");
        return CX_OK;
    }
    return n == 1 ? run_lens(ed, ed->buffer, found) : open_lens_picker(ed, line);
}

Status language_servers_code_lens_picker(const CommandContext *cc) {
    if (!lenses_on(cc->ed)) return CX_OK;
    return open_lens_picker(cc->ed, -1);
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
    LanguageServer *s = NULL;
    const char *state = NULL;
    const LspProgress *progress = NULL;
    Str name;
    StrBuf out;
    Status st;
    isize i;
    for (i = 0; i < b->server.count && !state && !progress; i++) {
        s = b->server.links[i].server;
        state = state_word(s);
        progress = state ? NULL : lsp_client_progress(&s->client);
    }
    if (!state && !progress) return (Str){0};
    name = server_name(s);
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

Status language_servers_log(Editor *ed, Str name) {
    LanguageServer *found[LANGUAGE_SERVERS_NAMED_MAX];
    isize n = named_servers(ed, name, found), i;
    Err err = {0};
    StrBuf text;
    Range end;
    Status st;
    if (n == 0) return CX_OK;
    strbuf_init(&text, ed->scratch);
    for (i = 0; i < n; i++) {
        Str shown = server_name(found[i]), log;
        TRY(byte_ring_read(&found[i]->client.log, ed->scratch, &log));
        if (n > 1 && log.len > 0) {
            TRY(strbuf_appendf(&text, "%s--- %.*s ---\n", text.len > 0 ? "\n" : "", (int)shown.len,
                               (const char *)shown.ptr));
        }
        TRY(strbuf_append(&text, log));
    }
    if (text.len == 0) {
        Str shown = server_name(found[0]);
        if (n == 1) {
            editor_message(ed, false, "%.*s has logged nothing", (int)shown.len,
                           (const char *)shown.ptr);
        } else {
            editor_message(ed, false, "No language server of this file has logged anything");
        }
        return CX_OK;
    }
    st = editor_open_text(ed, strbuf_str(&text), &err);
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

Status language_servers_buffer_uri(Arena *a, const Editor *ed, const Buffer *b, Str *out_uri) {
    Arena *tmp = ed && ed->scratch != a ? ed->scratch : a;
    ArenaMark mark = arena_mark(tmp);
    Str full;
    Status st;
    *out_uri = (Str){0};
    if (b->doc.path.len == 0) return CX_ERR_NOT_FOUND;
    st = os_full_path(tmp, b->doc.path, &full);
    if (st == CX_OK) st = lsp_uri_from_path(a, full, out_uri);
    if (tmp != a) arena_rewind(mark);
    return st;
}

Status language_servers_request(Editor *ed, Buffer *b, Str server_name_opt, Str method,
                                Str params_json, u64 timeout_ms, LspRawFn cb, void *user) {
    isize i;
    (void)ed;
    for (i = 0; i < b->server.count; i++) {
        const ServerLink *link = &b->server.links[i];
        LanguageServer *s = link->server;
        if (s->client.state != LSP_READY || link->opened != s->generation) continue;
        if (server_name_opt.len > 0 && !str_eq(server_name(s), server_name_opt)) continue;
        return lsp_client_request(&s->client, method, params_json, timeout_ms, cb, user);
    }
    return CX_ERR_NOT_FOUND;
}
