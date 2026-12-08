#include "lsp/client.h"

#include <stdarg.h>
#include <stdio.h>
#include <yyjson.h>

#include "core/path.h"
#include "core/str.h"
#include "lsp/uri.h"
#include "platform/os.h"

// What a waiting question was, which says how to read its answer.
enum { PENDING_FREE, PENDING_INITIALIZE, PENDING_SHUTDOWN, PENDING_LOCATIONS };

// Each question about places, by LspLocationKind: what it is called on the
// wire, the name the editor says it can ask it under, and the name the
// server says it can answer it under.
static const struct {
    const char *method;
    const char *client_capability;
    const char *server_capability;
} LOCATIONS[LSP_LOCATION_KIND_COUNT] = {
    {"textDocument/definition", "definition", "definitionProvider"},
    {"textDocument/declaration", "declaration", "declarationProvider"},
    {"textDocument/typeDefinition", "typeDefinition", "typeDefinitionProvider"},
    {"textDocument/implementation", "implementation", "implementationProvider"},
    {"textDocument/references", "references", "referencesProvider"},
};

// --- JSON in the message arena -----------------------------------------------------
//
// yyjson asks for memory through three functions. Here they hand out the
// client's message arena, which is reset for every message: nothing is
// freed one piece at a time.

static void *json_malloc(void *ctx, size_t size) {
    return arena_push(ctx, size, 16);
}

static void *json_realloc(void *ctx, void *ptr, size_t old_size, size_t size) {
    void *fresh = arena_push(ctx, size, 16);
    if (fresh && ptr) memcpy(fresh, ptr, old_size < size ? old_size : size);
    return fresh;
}

static void json_free(void *ctx, void *ptr) {
    (void)ctx;
    (void)ptr;
}

static yyjson_alc json_alc(Arena *a) {
    yyjson_alc alc = {json_malloc, json_realloc, json_free, a};
    return alc;
}

// A string of a JSON object, or empty if it has none by that name.
static Str json_str(yyjson_val *object, const char *key) {
    yyjson_val *value = yyjson_obj_get(object, key);
    if (!yyjson_is_str(value)) return (Str){0};
    return (Str){(const u8 *)yyjson_get_str(value), (isize)yyjson_get_len(value)};
}

// --- State ---------------------------------------------------------------------

static void set_state(LspClient *c, LspState state) {
    if (c->state == state) return;
    c->state = state;
    if (c->events.state_changed) c->events.state_changed(c->events.user, c);
}

// Everyone waiting for an answer is told there will be none.
static void cancel_pending(LspClient *c) {
    isize i;
    for (i = 0; i < LSP_PENDING_MAX; i++) {
        LspPending p = c->pending[i];
        c->pending[i] = (LspPending){0};
        if (p.id != 0 && p.kind == PENDING_LOCATIONS && p.locations) {
            p.locations(p.user, CX_ERR_CANCELLED, NULL, 0, (Str){0});
        }
    }
}

static void fail(LspClient *c, const char *fmt, ...) PRINTF_LIKE(2, 3);

// The conversation is over, and not by anyone's wish.
static void fail(LspClient *c, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(c->failure, sizeof c->failure, fmt, ap);
    va_end(ap);
    if (c->process) process_abandon(c->process);
    c->process = NULL;
    cancel_pending(c);
    set_state(c, LSP_FAILED);
}

// --- Sending -------------------------------------------------------------------

// Writes a message whose JSON is `doc` to the server.
static Status send_doc(LspClient *c, yyjson_mut_doc *doc) {
    yyjson_alc alc = json_alc(&c->message);
    StrBuf out;
    size_t len = 0;
    char *text;
    if (!c->process) return CX_ERR_IO;
    text = yyjson_mut_write_opts(doc, 0, &alc, &len, NULL);
    if (!text) return CX_ERR_OOM;
    strbuf_init(&out, &c->message);
    TRY(lsp_frame_write(&out, (Str){(const u8 *)text, (isize)len}));
    return process_write(c->process, strbuf_str(&out));
}

// A message in the making: `root` is the message, `params` what goes in
// its "params". Both live in the message arena, which this resets.
typedef struct Outgoing {
    yyjson_mut_doc *doc;
    yyjson_mut_val *root;
    yyjson_mut_val *params;
} Outgoing;

// Starts a message in the message arena, which this resets: a document
// whose root holds only "jsonrpc".
static Status start_message(LspClient *c, yyjson_mut_doc **doc, yyjson_mut_val **root) {
    yyjson_alc alc = json_alc(&c->message);
    arena_reset(&c->message);
    *doc = yyjson_mut_doc_new(&alc);
    *root = *doc ? yyjson_mut_obj(*doc) : NULL;
    if (!*root) return CX_ERR_OOM;
    yyjson_mut_doc_set_root(*doc, *root);
    // The adders return false only for want of memory, which the final
    // write would find too; one check at the end stands for all.
    yyjson_mut_obj_add_str(*doc, *root, "jsonrpc", "2.0");
    return CX_OK;
}

static Status begin(LspClient *c, const char *method, i64 id, Outgoing *out) {
    TRY(start_message(c, &out->doc, &out->root));
    out->params = yyjson_mut_obj(out->doc);
    if (!out->params) return CX_ERR_OOM;
    if (id != 0) yyjson_mut_obj_add_sint(out->doc, out->root, "id", id);
    yyjson_mut_obj_add_str(out->doc, out->root, "method", method);
    return yyjson_mut_obj_add_val(out->doc, out->root, "params", out->params) ? CX_OK : CX_ERR_OOM;
}

// A free place to remember a question in, or NULL.
static LspPending *free_pending(LspClient *c) {
    isize i;
    for (i = 0; i < LSP_PENDING_MAX; i++) {
        if (c->pending[i].id == 0) return &c->pending[i];
    }
    return NULL;
}

isize lsp_client_pending(const LspClient *c) {
    isize i, n = 0;
    for (i = 0; i < LSP_PENDING_MAX; i++) n += c->pending[i].id != 0;
    return n;
}

// {"uri": ...} under `key` of `parent`.
static void add_document(Outgoing *out, yyjson_mut_val *parent, const char *key, Str uri) {
    yyjson_mut_val *document = yyjson_mut_obj(out->doc);
    yyjson_mut_obj_add_strn(out->doc, document, "uri", (const char *)uri.ptr, (size_t)uri.len);
    yyjson_mut_obj_add_val(out->doc, parent, key, document);
}

static yyjson_mut_val *position_json(Outgoing *out, LspPosition p) {
    yyjson_mut_val *position = yyjson_mut_obj(out->doc);
    yyjson_mut_obj_add_sint(out->doc, position, "line", p.line);
    yyjson_mut_obj_add_sint(out->doc, position, "character", p.character);
    return position;
}

// --- Starting ------------------------------------------------------------------

static Status send_initialize(LspClient *c) {
    Outgoing out;
    yyjson_mut_val *capabilities, *general, *encodings, *document, *sync, *folders, *folder, *info;
    Str root_name;
    LspPending *pending = free_pending(c);
    i64 id;
    int kind;

    if (!pending) return CX_ERR_BUSY;
    id = ++c->next_id;
    TRY(begin(c, "initialize", id, &out));
    yyjson_mut_obj_add_sint(out.doc, out.params, "processId", os_process_id());
    info = yyjson_mut_obj(out.doc);
    yyjson_mut_obj_add_str(out.doc, info, "name", "celix");
    yyjson_mut_obj_add_val(out.doc, out.params, "clientInfo", info);
    yyjson_mut_obj_add_strn(out.doc, out.params, "rootUri", (const char *)c->root_uri.ptr,
                            (size_t)c->root_uri.len);

    // What the editor can do with what a server sends: little, so far,
    // and said plainly so that a server sends nothing else.
    capabilities = yyjson_mut_obj(out.doc);
    general = yyjson_mut_obj(out.doc);
    encodings = yyjson_mut_arr(out.doc);
    // Bytes if the server can count that way; the protocol's own if not.
    yyjson_mut_arr_add_str(out.doc, encodings, "utf-8");
    yyjson_mut_arr_add_str(out.doc, encodings, "utf-16");
    yyjson_mut_obj_add_val(out.doc, general, "positionEncodings", encodings);
    yyjson_mut_obj_add_val(out.doc, capabilities, "general", general);
    document = yyjson_mut_obj(out.doc);
    sync = yyjson_mut_obj(out.doc);
    yyjson_mut_obj_add_bool(out.doc, sync, "didSave", true);
    yyjson_mut_obj_add_val(out.doc, document, "synchronization", sync);
    yyjson_mut_obj_add_val(out.doc, document, "publishDiagnostics", yyjson_mut_obj(out.doc));
    for (kind = 0; kind < LSP_LOCATION_KIND_COUNT; kind++) {
        yyjson_mut_val *can = yyjson_mut_obj(out.doc);
        // Places may be said either way (see location_from_json); a use
        // is only ever said the plain way.
        if (kind != LSP_LOCATION_REFERENCES) {
            yyjson_mut_obj_add_bool(out.doc, can, "linkSupport", true);
        }
        yyjson_mut_obj_add_val(out.doc, document, LOCATIONS[kind].client_capability, can);
    }
    yyjson_mut_obj_add_val(out.doc, capabilities, "textDocument", document);
    yyjson_mut_obj_add_val(out.doc, out.params, "capabilities", capabilities);

    folders = yyjson_mut_arr(out.doc);
    folder = yyjson_mut_obj(out.doc);
    root_name = path_base(c->root_uri);
    yyjson_mut_obj_add_strn(out.doc, folder, "uri", (const char *)c->root_uri.ptr,
                            (size_t)c->root_uri.len);
    yyjson_mut_obj_add_strn(out.doc, folder, "name", (const char *)root_name.ptr,
                            (size_t)root_name.len);
    yyjson_mut_arr_add_val(folders, folder);
    yyjson_mut_obj_add_val(out.doc, out.params, "workspaceFolders", folders);

    *pending = (LspPending){id, PENDING_INITIALIZE, NULL, NULL};
    return send_doc(c, out.doc);
}

// The server's answer to the greeting: what it can do.
static void on_initialized(LspClient *c, yyjson_val *result) {
    yyjson_val *capabilities = yyjson_obj_get(result, "capabilities");
    yyjson_val *sync = yyjson_obj_get(capabilities, "textDocumentSync");
    Str encoding = json_str(capabilities, "positionEncoding");
    Outgoing out;
    i64 change = 0;
    int kind;

    c->encoding = str_eq(encoding, S("utf-8")) ? LSP_ENCODING_UTF8 : LSP_ENCODING_UTF16;
    // How it wants to hear of changes: a number, or an object with the
    // number in it. 0 not at all, 1 the whole text, 2 the changes.
    if (yyjson_is_obj(sync)) sync = yyjson_obj_get(sync, "change");
    if (yyjson_is_int(sync)) change = yyjson_get_sint(sync);
    c->sync_none = change == 0;
    c->sync_incremental = change == 2;
    // Either `true` or an object of options means yes.
    for (kind = 0; kind < LSP_LOCATION_KIND_COUNT; kind++) {
        yyjson_val *can = yyjson_obj_get(capabilities, LOCATIONS[kind].server_capability);
        c->can_locate[kind] = yyjson_is_obj(can) || yyjson_get_bool(can);
    }

    if (begin(c, "initialized", 0, &out) != CX_OK || send_doc(c, out.doc) != CX_OK) {
        fail(c, "%s: could not finish greeting it", c->name);
        return;
    }
    set_state(c, LSP_READY);
}

// --- Reading -------------------------------------------------------------------

static LspRange range_from_json(yyjson_val *range) {
    yyjson_val *start = yyjson_obj_get(range, "start"), *end = yyjson_obj_get(range, "end");
    LspRange r;
    r.start.line = (isize)yyjson_get_sint(yyjson_obj_get(start, "line"));
    r.start.character = (isize)yyjson_get_sint(yyjson_obj_get(start, "character"));
    r.end.line = (isize)yyjson_get_sint(yyjson_obj_get(end, "line"));
    r.end.character = (isize)yyjson_get_sint(yyjson_obj_get(end, "character"));
    return r;
}

// One place: a Location, or a LocationLink, which says the same thing in
// other words.
static bool location_from_json(yyjson_val *value, LspLocation *out) {
    Str uri = json_str(value, "uri");
    yyjson_val *range = yyjson_obj_get(value, "range");
    if (uri.len == 0) {
        uri = json_str(value, "targetUri");
        range = yyjson_obj_get(value, "targetSelectionRange");
    }
    if (uri.len == 0 || !yyjson_is_obj(range)) return false;
    out->uri = uri;
    out->range = range_from_json(range);
    return true;
}

// The answer to a question about places: one, a list, or none.
static void answer_locations(LspClient *c, LspPending p, yyjson_val *result) {
    isize cap = yyjson_is_arr(result) ? (isize)yyjson_arr_size(result) : 1, count = 0;
    LspLocation *items = ARENA_ARRAY(&c->incoming, LspLocation, cap > 0 ? cap : 1);
    yyjson_val *item;
    size_t index, max;
    if (!items) {
        p.locations(p.user, CX_ERR_OOM, NULL, 0, (Str){0});
        return;
    }
    if (yyjson_is_arr(result)) {
        yyjson_arr_foreach(result, index, max, item) {
            if (location_from_json(item, &items[count])) count++;
        }
    } else if (yyjson_is_obj(result) && location_from_json(result, &items[0])) {
        count = 1;
    }
    p.locations(p.user, CX_OK, items, count, (Str){0});
}

static void on_response(LspClient *c, yyjson_val *message) {
    yyjson_val *id = yyjson_obj_get(message, "id");
    yyjson_val *result = yyjson_obj_get(message, "result");
    yyjson_val *error = yyjson_obj_get(message, "error");
    Str error_text = json_str(error, "message");
    LspPending p = {0};
    isize i;

    if (!yyjson_is_int(id)) return; // not an answer to anything asked here
    for (i = 0; i < LSP_PENDING_MAX; i++) {
        if (c->pending[i].id != 0 && c->pending[i].id == yyjson_get_sint(id)) {
            p = c->pending[i];
            c->pending[i] = (LspPending){0};
            break;
        }
    }
    switch (p.kind) {
    case PENDING_INITIALIZE:
        if (error) {
            fail(c, "%s refused to start: %.*s", c->name, (int)error_text.len,
                 (const char *)error_text.ptr);
        } else {
            on_initialized(c, result);
        }
        break;
    case PENDING_SHUTDOWN: {
        // It has put its affairs in order; now it may go.
        Outgoing out;
        if (begin(c, "exit", 0, &out) == CX_OK && send_doc(c, out.doc) == CX_OK && c->process) {
            process_close_input(c->process);
        }
        break;
    }
    case PENDING_LOCATIONS:
        if (error) {
            p.locations(p.user, CX_ERR_IO, NULL, 0, error_text);
        } else {
            answer_locations(c, p, result);
        }
        break;
    default: break; // an answer to nothing: passed over
    }
}

static void on_diagnostics(LspClient *c, yyjson_val *params) {
    Str uri = json_str(params, "uri");
    yyjson_val *list = yyjson_obj_get(params, "diagnostics"), *item;
    isize cap = (isize)yyjson_arr_size(list), count = 0;
    LspDiagnostic *items;
    size_t index, max;

    if (!c->events.diagnostics || uri.len == 0) return;
    items = ARENA_ARRAY(&c->incoming, LspDiagnostic, cap > 0 ? cap : 1);
    if (!items) return;
    yyjson_arr_foreach(list, index, max, item) {
        yyjson_val *range = yyjson_obj_get(item, "range");
        yyjson_val *severity = yyjson_obj_get(item, "severity");
        i64 level = yyjson_is_int(severity) ? yyjson_get_sint(severity) : 0;
        if (!yyjson_is_obj(range)) continue;
        items[count].range = range_from_json(range);
        // A diagnostic with no severity is for the client to weigh: an error.
        items[count].severity =
            level >= LSP_ERROR && level <= LSP_HINT ? (LspSeverity)level : LSP_ERROR;
        items[count].message = json_str(item, "message");
        items[count].source = json_str(item, "source");
        count++;
    }
    c->events.diagnostics(c->events.user, c, uri, items, count);
}

// The server asks something of the editor. It is owed an answer, even
// when the answer is that the editor does not do that.
static void on_request(LspClient *c, yyjson_val *message, Str method) {
    yyjson_mut_doc *doc;
    yyjson_mut_val *root;
    yyjson_val *params = yyjson_obj_get(message, "params");
    Status st;

    if (start_message(c, &doc, &root) != CX_OK) return;
    yyjson_mut_obj_add_val(doc, root, "id",
                           yyjson_val_mut_copy(doc, yyjson_obj_get(message, "id")));
    if (str_eq(method, S("workspace/configuration"))) {
        // Settings for each thing asked about: there are none, each time.
        yyjson_mut_val *answers = yyjson_mut_arr(doc);
        size_t n = yyjson_arr_size(yyjson_obj_get(params, "items")), i;
        for (i = 0; i < n; i++) yyjson_mut_arr_add_null(doc, answers);
        yyjson_mut_obj_add_val(doc, root, "result", answers);
    } else if (str_eq(method, S("client/registerCapability")) ||
               str_eq(method, S("client/unregisterCapability")) ||
               str_eq(method, S("window/workDoneProgress/create"))) {
        // Agreed to, and then nothing is done with it.
        yyjson_mut_obj_add_null(doc, root, "result");
    } else {
        yyjson_mut_val *error = yyjson_mut_obj(doc);
        yyjson_mut_obj_add_sint(doc, error, "code", -32601); // "method not found"
        yyjson_mut_obj_add_str(doc, error, "message", "celix does not do this");
        yyjson_mut_obj_add_val(doc, root, "error", error);
    }
    // If it cannot be sent, the server is gone, which is found out elsewhere.
    st = send_doc(c, doc);
    (void)st;
}

static void on_notification(LspClient *c, yyjson_val *message, Str method) {
    yyjson_val *params = yyjson_obj_get(message, "params");
    if (str_eq(method, S("textDocument/publishDiagnostics"))) {
        on_diagnostics(c, params);
    } else if (str_eq(method, S("window/showMessage")) && c->events.message) {
        yyjson_val *type = yyjson_obj_get(params, "type");
        // 1 is an error, 2 a warning; the rest is news.
        c->events.message(c->events.user, c, yyjson_get_sint(type) == 1,
                          json_str(params, "message"));
    }
    // Everything else (logs, progress) is not shown anywhere yet.
}

// One whole message from the server.
static void on_message(LspClient *c, Str body) {
    yyjson_alc alc = json_alc(&c->incoming);
    yyjson_doc *doc;
    yyjson_val *root;
    Str method;
    char *copy;

    // Read in place, in a copy the reader may write in and has room to
    // run past the end of: the arena for what is read, reset for each
    // message.
    arena_reset(&c->incoming);
    copy = arena_push_zero(&c->incoming, (usize)body.len + YYJSON_PADDING_SIZE, 1);
    if (!copy) return;
    memcpy(copy, body.ptr, (usize)body.len);
    doc = yyjson_read_opts(copy, (size_t)body.len, YYJSON_READ_INSITU, &alc, NULL);
    root = doc ? yyjson_doc_get_root(doc) : NULL;
    if (!yyjson_is_obj(root)) {
        fail(c, "%s sent something that is not a message", c->name);
        return;
    }
    method = json_str(root, "method");
    if (method.len == 0) {
        on_response(c, root);
    } else if (yyjson_obj_get(root, "id")) {
        on_request(c, root, method);
    } else {
        on_notification(c, root, method);
    }
}

static void on_stdout(void *user, Str bytes) {
    LspClient *c = user;
    bool found = true;
    Str body;
    Status st = lsp_frame_feed(&c->frame, bytes);
    // A message may end the conversation (it was not one): stop reading then.
    while (st == CX_OK && found && c->process) {
        st = lsp_frame_next(&c->frame, &found, &body);
        if (st == CX_OK && found) on_message(c, body);
    }
    if (st != CX_OK && c->process) {
        fail(c, "%s sent something that is not a message", c->name);
    }
}

// Keeps the last line the program wrote to its error stream.
static void on_stderr(void *user, Str bytes) {
    LspClient *c = user;
    last_line_feed(&c->last_error, bytes);
}

static void on_exit(void *user, i64 exit_code, bool killed) {
    LspClient *c = user;
    const char *why;
    c->process = NULL;
    if (c->state == LSP_STOPPING) {
        cancel_pending(c);
        set_state(c, LSP_STOPPED);
        return;
    }
    (void)killed;
    why = last_line_text(&c->last_error);
    fail(c, "%s stopped (exit code %d)%s%s", c->name, (int)exit_code, why[0] ? ": " : "", why);
}

Status lsp_client_start(LspClient *c, Loop *loop, const Str *command, isize command_count, Str root,
                        const LspEvents *events, Err *err) {
    ProcessOptions options = {0};
    Str *args, program, base;
    isize i, n;
    Status st;

    if (c->process) return ERR(err, CX_ERR_BUSY, "the language server is already running");
    if (command_count <= 0) return ERR(err, CX_ERR_INVALID_ARG, "no language server to start");
    lsp_client_destroy(c);
    if (events) c->events = *events;
    st = arena_init(&c->arena, MB(4));
    if (st == CX_OK) st = arena_init(&c->message, GB(1));
    if (st == CX_OK) st = arena_init(&c->incoming, GB(1));
    if (st == CX_OK) st = lsp_frame_init(&c->frame);
    if (st == CX_OK) st = lsp_uri_from_path(&c->arena, root, &c->root_uri);
    if (st != CX_OK) {
        st = ERR(err, st, "cannot get ready to start a language server: %s", status_name(st));
        goto fail;
    }
    // The name it goes by in messages: the program's, without its directory.
    base = path_base(command[0]);
    n = base.len < (isize)sizeof c->name - 1 ? base.len : (isize)sizeof c->name - 1;
    memcpy(c->name, base.ptr, (usize)n);
    c->name[n] = 0;

    // Found as a shell would find it, so that a server installed as a
    // script is found too.
    if (os_find_command(&c->message, command[0], &program) != CX_OK) {
        st = ERR(err, CX_ERR_NOT_FOUND, "%.*s is not installed (or not on PATH)",
                 (int)command[0].len, (const char *)command[0].ptr);
        goto fail;
    }
    args = ARENA_ARRAY(&c->message, Str, command_count);
    if (!args) {
        st = ERR(err, CX_ERR_OOM, "out of memory");
        goto fail;
    }
    args[0] = program;
    for (i = 1; i < command_count; i++) args[i] = command[i];
    options.args = args;
    options.arg_count = command_count;
    options.cwd = root;
    options.with_input = true;
    options.on_stdout = on_stdout;
    options.on_stderr = on_stderr;
    options.on_exit = on_exit;
    options.user = c;
    st = process_spawn(loop, &c->message, &options, &c->process, err);
    if (st != CX_OK) goto fail;
    c->state = LSP_STARTING;
    st = send_initialize(c);
    if (st != CX_OK) {
        st = ERR(err, st, "cannot greet the language server: %s", status_name(st));
        goto fail;
    }
    return CX_OK;

fail:
    lsp_client_destroy(c);
    return st;
}

void lsp_client_stop(LspClient *c) {
    Outgoing out;
    i64 id;
    if (!c->process) return;
    if (c->state == LSP_READY) {
        cancel_pending(c);
        c->state = LSP_STOPPING;
        id = ++c->next_id;
        if (begin(c, "shutdown", id, &out) == CX_OK) {
            // "shutdown" takes no parameters at all.
            yyjson_mut_obj_remove_key(out.root, "params");
            *free_pending(c) = (LspPending){id, PENDING_SHUTDOWN, NULL, NULL};
            if (send_doc(c, out.doc) == CX_OK) {
                if (c->events.state_changed) c->events.state_changed(c->events.user, c);
                return;
            }
        }
    }
    process_abandon(c->process);
    c->process = NULL;
    cancel_pending(c);
    set_state(c, LSP_STOPPED);
}

void lsp_client_destroy(LspClient *c) {
    if (c->process) process_abandon(c->process);
    c->process = NULL;
    cancel_pending(c);
    lsp_frame_destroy(&c->frame);
    if (c->arena.base) arena_destroy(&c->arena);
    if (c->message.base) arena_destroy(&c->message);
    if (c->incoming.base) arena_destroy(&c->incoming);
    *c = (LspClient){0};
}

// --- Documents -----------------------------------------------------------------

// The whole of a text as one JSON string under `key`.
static Status add_text(LspClient *c, Outgoing *out, yyjson_mut_val *parent, const char *key,
                       Rope text) {
    Str flat;
    TRY(rope_to_str(&c->message, text, &flat));
    return yyjson_mut_obj_add_strn(out->doc, parent, key, (const char *)flat.ptr, (size_t)flat.len)
               ? CX_OK
               : CX_ERR_OOM;
}

Status lsp_did_open(LspClient *c, Str uri, Str language, i64 version, Rope text) {
    Outgoing out;
    yyjson_mut_val *document;
    if (c->state != LSP_READY) return CX_ERR_BUSY;
    if (c->sync_none) return CX_OK;
    TRY(begin(c, "textDocument/didOpen", 0, &out));
    document = yyjson_mut_obj(out.doc);
    yyjson_mut_obj_add_strn(out.doc, document, "uri", (const char *)uri.ptr, (size_t)uri.len);
    yyjson_mut_obj_add_strn(out.doc, document, "languageId", (const char *)language.ptr,
                            (size_t)language.len);
    yyjson_mut_obj_add_sint(out.doc, document, "version", version);
    TRY(add_text(c, &out, document, "text", text));
    yyjson_mut_obj_add_val(out.doc, out.params, "textDocument", document);
    return send_doc(c, out.doc);
}

// {"uri", "version"} and an empty list of changes, for the two ways of
// saying a document changed.
static Status begin_change(LspClient *c, Str uri, i64 version, Outgoing *out,
                           yyjson_mut_val **out_changes) {
    yyjson_mut_val *document;
    TRY(begin(c, "textDocument/didChange", 0, out));
    document = yyjson_mut_obj(out->doc);
    yyjson_mut_obj_add_strn(out->doc, document, "uri", (const char *)uri.ptr, (size_t)uri.len);
    yyjson_mut_obj_add_sint(out->doc, document, "version", version);
    yyjson_mut_obj_add_val(out->doc, out->params, "textDocument", document);
    *out_changes = yyjson_mut_arr(out->doc);
    return yyjson_mut_obj_add_val(out->doc, out->params, "contentChanges", *out_changes)
               ? CX_OK
               : CX_ERR_OOM;
}

Status lsp_did_change(LspClient *c, Str uri, i64 version, const LspChange *changes, isize count) {
    Outgoing out;
    yyjson_mut_val *list;
    isize i;
    if (c->state != LSP_READY) return CX_ERR_BUSY;
    if (c->sync_none || count == 0) return CX_OK;
    if (!c->sync_incremental) return CX_ERR_UNSUPPORTED;
    TRY(begin_change(c, uri, version, &out, &list));
    for (i = 0; i < count; i++) {
        yyjson_mut_val *change = yyjson_mut_obj(out.doc), *range = yyjson_mut_obj(out.doc);
        yyjson_mut_obj_add_val(out.doc, range, "start",
                               position_json(&out, changes[i].range.start));
        yyjson_mut_obj_add_val(out.doc, range, "end", position_json(&out, changes[i].range.end));
        yyjson_mut_obj_add_val(out.doc, change, "range", range);
        yyjson_mut_obj_add_strn(out.doc, change, "text", (const char *)changes[i].text.ptr,
                                (size_t)changes[i].text.len);
        if (!yyjson_mut_arr_add_val(list, change)) return CX_ERR_OOM;
    }
    return send_doc(c, out.doc);
}

Status lsp_did_change_whole(LspClient *c, Str uri, i64 version, Rope text) {
    Outgoing out;
    yyjson_mut_val *list, *change;
    if (c->state != LSP_READY) return CX_ERR_BUSY;
    if (c->sync_none) return CX_OK;
    TRY(begin_change(c, uri, version, &out, &list));
    change = yyjson_mut_obj(out.doc);
    TRY(add_text(c, &out, change, "text", text));
    if (!yyjson_mut_arr_add_val(list, change)) return CX_ERR_OOM;
    return send_doc(c, out.doc);
}

// A notification that says only which document.
static Status document_notice(LspClient *c, const char *method, Str uri) {
    Outgoing out;
    if (c->state != LSP_READY) return CX_ERR_BUSY;
    if (c->sync_none) return CX_OK;
    TRY(begin(c, method, 0, &out));
    add_document(&out, out.params, "textDocument", uri);
    return send_doc(c, out.doc);
}

Status lsp_did_save(LspClient *c, Str uri) {
    return document_notice(c, "textDocument/didSave", uri);
}

Status lsp_did_close(LspClient *c, Str uri) {
    return document_notice(c, "textDocument/didClose", uri);
}

// --- Questions -----------------------------------------------------------------

Status lsp_locations(LspClient *c, LspLocationKind kind, Str uri, LspPosition position,
                     LspLocationsFn fn, void *user) {
    Outgoing out;
    LspPending *pending = free_pending(c);
    i64 id;
    Status st;
    ASSERT(kind >= 0 && kind < LSP_LOCATION_KIND_COUNT);
    if (c->state != LSP_READY || !pending) return CX_ERR_BUSY;
    if (!c->can_locate[kind]) return CX_ERR_UNSUPPORTED;
    id = ++c->next_id;
    TRY(begin(c, LOCATIONS[kind].method, id, &out));
    add_document(&out, out.params, "textDocument", uri);
    yyjson_mut_obj_add_val(out.doc, out.params, "position", position_json(&out, position));
    if (kind == LSP_LOCATION_REFERENCES) {
        yyjson_mut_val *context = yyjson_mut_obj(out.doc);
        yyjson_mut_obj_add_bool(out.doc, context, "includeDeclaration", true);
        yyjson_mut_obj_add_val(out.doc, out.params, "context", context);
    }
    st = send_doc(c, out.doc);
    if (st == CX_OK) *pending = (LspPending){id, PENDING_LOCATIONS, fn, user};
    return st;
}
