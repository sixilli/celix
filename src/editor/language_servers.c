#include "editor/language_servers.h"

#include <stdio.h>

#include "core/path.h"
#include "core/str.h"
#include "core/strbuf.h"
#include "core/text.h"
#include "editor/cursor.h"
#include "editor/editor.h"
#include "editor/workspace.h"
#include "lsp/uri.h"
#include "platform/os.h"

// More separate changes than this since the server was last told, and it
// is sent the whole text instead: one message, however many places.
#define CHANGES_MAX 256

// How much of a line is shown beside a place in a picker, in bytes.
#define PLACE_TEXT_MAX 300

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
static Buffer *buffer_for_uri(Editor *ed, const LanguageServer *s, Str uri) {
    ArenaMark mark = arena_mark(ed->scratch);
    Buffer *found = NULL;
    isize i;
    for (i = 0; i < ed->buffer_count && !found; i++) {
        Buffer *b = ed->buffers[i];
        Str have;
        if (b->server.server != s || b->server.opened != s->generation) continue;
        if (document_uri(&b->doc, ed->scratch, &have) == CX_OK && str_eq(have, uri)) found = b;
    }
    arena_rewind(mark);
    return found;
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

static void on_state(void *user, LspClient *c) {
    LanguageServer *s = user;
    Editor *ed = s->ed;
    if (c->state == LSP_FAILED) {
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

static void on_diagnostics(void *user, LspClient *c, Str uri, const LspDiagnostic *items,
                           isize count) {
    LanguageServer *s = user;
    Editor *ed = s->ed;
    ArenaMark mark = arena_mark(ed->scratch);
    Buffer *b = buffer_for_uri(ed, s, uri);
    Diagnostic *list;
    isize i;

    // About a file that is not open: there is nowhere to show it yet.
    if (!b) return;
    list = ARENA_ARRAY(ed->scratch, Diagnostic, count > 0 ? count : 1);
    if (!list) {
        diagnostics_clear(&b->doc.diagnostics);
        editor_wake(ed);
        return;
    }
    for (i = 0; i < count; i++) {
        list[i].from = offset_now(&b->doc, items[i].range.start, c->encoding, ASSOC_AFTER);
        list[i].to = offset_now(&b->doc, items[i].range.end, c->encoding, ASSOC_BEFORE);
        list[i].severity = severity_from(items[i].severity);
        list[i].message = items[i].message;
        list[i].source = items[i].source;
    }
    if (diagnostics_set(&b->doc.diagnostics, list, count, b->doc.text.len) != CX_OK) {
        // Out of memory for them: none is better than a wrong list.
        diagnostics_clear(&b->doc.diagnostics);
    }
    arena_rewind(mark);
    editor_wake(ed);
}

static void on_server_message(void *user, LspClient *c, bool is_error, Str text) {
    LanguageServer *s = user;
    editor_message(s->ed, is_error, "%s: %.*s", c->name, (int)text.len, (const char *)text.ptr);
    editor_wake(s->ed);
}

// --- Starting --------------------------------------------------------------------

static Status start(Editor *ed, LanguageServer *s) {
    LspEvents events = {s, on_state, on_diagnostics, on_server_message};
    Err err = {0};
    Status st;
    s->generation++;
    s->start_failed = false;
    st = lsp_client_start(&s->client, ed->loop, s->language->server, s->language->server_count,
                          s->root, &events, &err);
    if (st != CX_OK) {
        s->start_failed = true;
        editor_message(ed, true, "%s", err.msg[0] ? err.msg : status_name(st));
    }
    return st;
}

// The server for `language` in the workspace `root`: the one there is, or
// one started now. NULL if there is none and none can be started.
static LanguageServer *server_for(Editor *ed, Language *language, Str root) {
    LanguageServers *all = &ed->language_servers;
    LanguageServer *free_slot = NULL;
    Status st;
    isize i;
    for (i = 0; i < LANGUAGE_SERVERS_MAX; i++) {
        LanguageServer *s = &all->items[i];
        if (!s->language) {
            if (!free_slot) free_slot = s;
            continue;
        }
        if (s->language == language && str_eq(s->root, root)) return s;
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
    if (start(ed, free_slot) != CX_OK) free_slot->start_failed = true;
    return free_slot;
}

// Works out which server a buffer belongs with, when its language is new.
static void find_server(Editor *ed, Buffer *b) {
    BufferServer *bs = &b->server;
    Language *language = b->doc.syntax.language;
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

    if (bs->language != d->syntax.language) {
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

void language_servers_sync(Editor *ed) {
    isize i;
    if (!ed->loop || !ed->use_language_servers) return;
    for (i = 0; i < ed->buffer_count; i++) sync_buffer(ed, ed->buffers[i]);
}

void language_servers_saved(Editor *ed, Buffer *b) {
    ArenaMark mark = arena_mark(ed->scratch);
    LanguageServer *s = b->server.server;
    Str uri;
    if (!s || b->server.opened != s->generation || s->client.state != LSP_READY) return;
    if (document_uri(&b->doc, ed->scratch, &uri) == CX_OK) {
        // The server must know the text before it hears it was saved.
        Status ignored = send_changes(ed, b, uri);
        if (ignored == CX_OK) ignored = lsp_did_save(&s->client, uri);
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

void language_servers_destroy(Editor *ed) {
    LanguageServers *all = &ed->language_servers;
    isize i;
    for (i = 0; i < LANGUAGE_SERVERS_MAX; i++) {
        LanguageServer *s = &all->items[i];
        lsp_client_destroy(&s->client);
        if (s->arena.base) arena_destroy(&s->arena);
    }
    if (all->places_arena.base) arena_destroy(&all->places_arena);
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
        editor_message(ed, true, "%s has no file name for a language server to know it by",
                       language->name);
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
    LanguageServer *s = current_server(ed, false);
    if (!s) return CX_OK;
    lsp_client_destroy(&s->client);
    // Its documents are opened afresh, and their diagnostics dropped, at
    // the next frame: the new run is another generation.
    if (start(ed, s) == CX_OK) {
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

static void on_places(void *user, Status st, const LspLocation *items, isize count, Str error) {
    ServerQuestion *slot = user;
    ServerQuestion q = *slot;
    Editor *ed = q.ed;
    LanguageServers *all = &ed->language_servers;
    const char *thing = PLACES[q.kind].thing;
    Window *asker, *edited = ed->window;
    const Document *d;
    ArenaMark mark;
    isize i;
    Status done = CX_OK;

    *slot = (ServerQuestion){0};
    // The client is going away (it was stopped, or the editor is closing):
    // nobody is waiting any more. And an answer to a question asked
    // before the last one is not what the user is waiting for.
    if (st == CX_ERR_CANCELLED || q.sequence != all->asked) return;
    // Nor is one that comes after they have gone on to something else: the
    // window closed or showing another buffer, a change to the text, typing,
    // a prompt or a picker.
    asker = editor_window_by_id(ed, q.window);
    if (!asker || asker->buffer->id != q.buffer) return;
    d = &asker->buffer->doc;
    if (d->has_pending || d->history.current != q.revision || d->history_drops != q.history_drops ||
        (ed->mode != MODE_NORMAL && ed->mode != MODE_SELECT)) {
        return;
    }
    if (st != CX_OK) {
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
                          ed->doc->history.current, ed->doc->history_drops};
    return CX_OK;
}

// How a server is doing, in a word; NULL if it is ready, which is the
// usual case and not worth saying.
static const char *state_word(const LanguageServer *s) {
    if (s->start_failed) return "not started";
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
    Str name;
    StrBuf out;
    if (!state) return (Str){0};
    name = server_name(s->language);
    strbuf_init(&out, ed->scratch);
    if (strbuf_append(&out, name) != CX_OK || strbuf_appendf(&out, ": %s", state) != CX_OK) {
        return name;
    }
    return strbuf_str(&out);
}
