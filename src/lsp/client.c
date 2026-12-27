#include "lsp/client.h"

#include <stdarg.h>
#include <stdio.h>
#include <yyjson.h>

#include "core/log.h"
#include "core/number.h"
#include "core/path.h"
#include "core/str.h"
#include "core/utf8.h"
#include "lsp/settings.h"
#include "lsp/uri.h"
#include "platform/os.h"

// What a waiting question was, which says how to read its answer.
// PENDING_EXIT is no question: it is the wait for the program to end once
// it has agreed to, sent nothing and answered by nothing.
enum {
    PENDING_FREE,
    PENDING_INITIALIZE,
    PENDING_SHUTDOWN,
    PENDING_LOCATIONS,
    PENDING_EDITS,
    PENDING_HOVER,
    PENDING_SYMBOLS,
    PENDING_RENAME,
    PENDING_PREPARE_RENAME,
    PENDING_SIGNATURE,
    PENDING_COMPLETION,
    PENDING_RESOLVE, // completionItem/resolve: answered by one item, to the `completion` function
    PENDING_HIGHLIGHT,
    PENDING_CODE_ACTIONS,
    PENDING_CODE_ACTION_RESOLVE, // codeAction/resolve: one action, to the `code_actions` function
    PENDING_EXECUTE,
    PENDING_INLAY_HINTS,
    PENDING_WORKSPACE_DIAGNOSTICS,
    PENDING_DIAGNOSTIC,
    PENDING_TOKENS,
    PENDING_CODE_LENS,
    PENDING_CODE_LENS_RESOLVE, // codeLens/resolve: one lens, to the `code_lenses` function
    // Call hierarchy, all answered to the `calls` function: the item at a
    // place, then what calls it and what it calls.
    PENDING_PREPARE_CALLS,
    PENDING_INCOMING_CALLS,
    PENDING_OUTGOING_CALLS,
    PENDING_RAW,
    PENDING_EXIT
};

#define PENDING_IS_CALLS(kind) ((kind) >= PENDING_PREPARE_CALLS && (kind) <= PENDING_OUTGOING_CALLS)

// The token types and modifiers the editor knows of, as the protocol names
// them; a server may name others in its legend.
static const char *const TOKEN_TYPES[] = {
    "namespace", "type",     "class",    "enum",     "interface", "struct", "typeParameter",
    "parameter", "variable", "property", "enumMember", "event",   "function", "method",
    "macro",     "keyword",  "modifier", "comment",  "string",    "number", "regexp",
    "operator",  "decorator", "label"};
static const char *const TOKEN_MODIFIERS[] = {
    "declaration", "definition", "readonly",     "static",        "deprecated",
    "abstract",    "async",      "modification", "documentation", "defaultLibrary"};

// The most modifiers of a legend that are kept: one for each bit of a token's.
#define TOKEN_MODIFIERS_MAX 32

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
    if (state != LSP_READY) memset(c->progress, 0, sizeof c->progress);
    if (c->events.state_changed) c->events.state_changed(c->events.user, c);
}

// Everyone waiting for an answer is told there will be none.
static void cancel_pending(LspClient *c) {
    isize i;
    if (c->timer) loop_timer_cancel(c->timer);
    c->timer = NULL;
    for (i = 0; i < LSP_PENDING_MAX; i++) {
        LspPending p = c->pending[i];
        c->pending[i] = (LspPending){0};
        if (p.id != 0 && p.kind == PENDING_LOCATIONS && p.locations) {
            p.locations(p.user, CX_ERR_CANCELLED, NULL, 0, (Str){0});
        }
        if (p.id != 0 && p.kind == PENDING_EDITS) {
            p.edits(p.user, CX_ERR_CANCELLED, NULL, 0, (Str){0});
        }
        if (p.id != 0 && p.kind == PENDING_HOVER) {
            p.hover(p.user, CX_ERR_CANCELLED, (Str){0}, false, (Str){0});
        }
        if (p.id != 0 && p.kind == PENDING_SYMBOLS) {
            p.symbols(p.user, CX_ERR_CANCELLED, NULL, 0, (Str){0});
        }
        if (p.id != 0 && p.kind == PENDING_RENAME) {
            p.workspace_edit(p.user, CX_ERR_CANCELLED, NULL, (Str){0});
        }
        if (p.id != 0 && p.kind == PENDING_PREPARE_RENAME) {
            p.prepare_rename(p.user, CX_ERR_CANCELLED, NULL, (Str){0}, (Str){0});
        }
        if (p.id != 0 && p.kind == PENDING_SIGNATURE) {
            p.signature(p.user, CX_ERR_CANCELLED, NULL, (Str){0});
        }
        if (p.id != 0 && (p.kind == PENDING_COMPLETION || p.kind == PENDING_RESOLVE)) {
            p.completion(p.user, CX_ERR_CANCELLED, NULL, 0, false, (Str){0});
        }
        if (p.id != 0 && p.kind == PENDING_HIGHLIGHT) {
            p.ranges(p.user, CX_ERR_CANCELLED, NULL, 0, (Str){0});
        }
        if (p.id != 0 &&
            (p.kind == PENDING_CODE_ACTIONS || p.kind == PENDING_CODE_ACTION_RESOLVE)) {
            p.code_actions(p.user, CX_ERR_CANCELLED, NULL, 0, (Str){0});
        }
        if (p.id != 0 && p.kind == PENDING_EXECUTE) p.done(p.user, CX_ERR_CANCELLED, (Str){0});
        if (p.id != 0 && p.kind == PENDING_INLAY_HINTS) {
            p.inlay_hints(p.user, CX_ERR_CANCELLED, NULL, 0, (Str){0});
        }
        if (p.id != 0 && p.kind == PENDING_WORKSPACE_DIAGNOSTICS) {
            p.workspace_diagnostics(p.user, CX_ERR_CANCELLED, NULL, 0, (Str){0});
        }
        if (p.id != 0 && p.kind == PENDING_DIAGNOSTIC) {
            p.diagnostic_report(p.user, CX_ERR_CANCELLED, false, (Str){0}, NULL, 0, NULL, 0,
                                (Str){0});
        }
        if (p.id != 0 && p.kind == PENDING_TOKENS) {
            p.tokens(p.user, CX_ERR_CANCELLED, NULL, (Str){0});
        }
        if (p.id != 0 && PENDING_IS_CALLS(p.kind)) {
            p.calls(p.user, CX_ERR_CANCELLED, NULL, 0, (Str){0});
        }
        if (p.id != 0 && (p.kind == PENDING_CODE_LENS || p.kind == PENDING_CODE_LENS_RESOLVE)) {
            p.code_lenses(p.user, CX_ERR_CANCELLED, NULL, 0, (Str){0});
        }
        if (p.id != 0 && p.kind == PENDING_RAW) {
            p.raw(p.user, CX_ERR_CANCELLED, (Str){0}, (Str){0});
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
    yyjson_alc alc = lsp_json_alc(&c->message);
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
    yyjson_alc alc = lsp_json_alc(&c->message);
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

const LspProgress *lsp_client_progress(const LspClient *c) {
    const LspProgress *latest = NULL;
    isize i;
    for (i = 0; i < LSP_PROGRESS_MAX; i++) {
        if (c->progress[i].active && (!latest || c->progress[i].stamp > latest->stamp)) {
            latest = &c->progress[i];
        }
    }
    return latest;
}

// Tells the server it need not answer question `id`. If that cannot be
// sent, the server is gone, which is found out elsewhere.
static void send_cancel(LspClient *c, i64 id) {
    Outgoing out;
    Status ignored = begin(c, "$/cancelRequest", 0, &out);
    if (ignored == CX_OK) {
        yyjson_mut_obj_add_sint(out.doc, out.params, "id", id);
        ignored = send_doc(c, out.doc);
    }
    (void)ignored;
}

// The client's timer: everything whose deadline has passed is given up
// on, and the timer is set again for the earliest of the rest. Whoever
// is told so is told last, when the client is in order again: they may
// ask something new.
static void on_timer(void *user) {
    LspClient *c = user;
    LspPending late[LSP_PENDING_MAX];
    u64 now = loop_now_ms(c->loop), next = 0;
    isize i, count = 0;
    bool greeting = false, goodbye = false, lost = false;

    loop_timer_cancel(c->timer);
    c->timer = NULL;
    for (i = 0; i < LSP_PENDING_MAX; i++) {
        LspPending p = c->pending[i];
        if (p.id == 0) continue;
        if (p.deadline > now) {
            if (next == 0 || p.deadline < next) next = p.deadline;
            continue;
        }
        c->pending[i] = (LspPending){0};
        if (p.kind == PENDING_INITIALIZE) {
            greeting = true;
        } else if (p.kind == PENDING_SHUTDOWN || p.kind == PENDING_EXIT) {
            goodbye = true;
        } else {
            send_cancel(c, p.id);
            late[count++] = p;
        }
    }
    if (next != 0) {
        lost = loop_timer_start(c->loop, next - now, 0, on_timer, c, &c->timer, NULL) != CX_OK;
        c->timer_at = next;
    }
    if (greeting) fail(c, "%s did not answer the greeting in time", c->name);
    if (goodbye && c->process) process_kill(c->process);
    if (lost) fail(c, "%s: out of memory for its timer", c->name);
    for (i = 0; i < count; i++) {
        LspPending p = late[i];
        if (p.kind == PENDING_LOCATIONS) p.locations(p.user, CX_ERR_TIMEOUT, NULL, 0, (Str){0});
        if (p.kind == PENDING_EDITS) p.edits(p.user, CX_ERR_TIMEOUT, NULL, 0, (Str){0});
        if (p.kind == PENDING_HOVER) p.hover(p.user, CX_ERR_TIMEOUT, (Str){0}, false, (Str){0});
        if (p.kind == PENDING_SYMBOLS) p.symbols(p.user, CX_ERR_TIMEOUT, NULL, 0, (Str){0});
        if (p.kind == PENDING_RENAME) p.workspace_edit(p.user, CX_ERR_TIMEOUT, NULL, (Str){0});
        if (p.kind == PENDING_PREPARE_RENAME) {
            p.prepare_rename(p.user, CX_ERR_TIMEOUT, NULL, (Str){0}, (Str){0});
        }
        if (p.kind == PENDING_SIGNATURE) p.signature(p.user, CX_ERR_TIMEOUT, NULL, (Str){0});
        if (p.kind == PENDING_COMPLETION || p.kind == PENDING_RESOLVE) {
            p.completion(p.user, CX_ERR_TIMEOUT, NULL, 0, false, (Str){0});
        }
        if (p.kind == PENDING_HIGHLIGHT) p.ranges(p.user, CX_ERR_TIMEOUT, NULL, 0, (Str){0});
        if (p.kind == PENDING_CODE_ACTIONS || p.kind == PENDING_CODE_ACTION_RESOLVE) {
            p.code_actions(p.user, CX_ERR_TIMEOUT, NULL, 0, (Str){0});
        }
        if (p.kind == PENDING_EXECUTE) p.done(p.user, CX_ERR_TIMEOUT, (Str){0});
        if (p.kind == PENDING_INLAY_HINTS) {
            p.inlay_hints(p.user, CX_ERR_TIMEOUT, NULL, 0, (Str){0});
        }
        if (p.kind == PENDING_WORKSPACE_DIAGNOSTICS) {
            p.workspace_diagnostics(p.user, CX_ERR_TIMEOUT, NULL, 0, (Str){0});
        }
        if (p.kind == PENDING_DIAGNOSTIC) {
            p.diagnostic_report(p.user, CX_ERR_TIMEOUT, false, (Str){0}, NULL, 0, NULL, 0,
                                (Str){0});
        }
        if (p.kind == PENDING_TOKENS) p.tokens(p.user, CX_ERR_TIMEOUT, NULL, (Str){0});
        if (PENDING_IS_CALLS(p.kind)) p.calls(p.user, CX_ERR_TIMEOUT, NULL, 0, (Str){0});
        if (p.kind == PENDING_CODE_LENS || p.kind == PENDING_CODE_LENS_RESOLVE) {
            p.code_lenses(p.user, CX_ERR_TIMEOUT, NULL, 0, (Str){0});
        }
        if (p.kind == PENDING_RAW) p.raw(p.user, CX_ERR_TIMEOUT, (Str){0}, (Str){0});
    }
}

// Keeps track of `sent`, what was just sent (a question, or for
// PENDING_EXIT none), to be given up on if it is not answered in time: in
// its own `timeout_ms` if it has one. The timer is moved up if this one's
// time comes before it fires.
static Status remember(LspClient *c, LspPending sent) {
    LspPending *p = free_pending(c);
    u64 now = loop_now_ms(c->loop);
    u64 deadline = now + (sent.timeout_ms > 0 ? sent.timeout_ms : c->timeout_ms);
    if (!p) return CX_ERR_BUSY;
    if (!c->timer || deadline < c->timer_at) {
        LoopTimer *timer = NULL;
        TRY(loop_timer_start(c->loop, deadline - now, 0, on_timer, c, &timer, NULL));
        if (c->timer) loop_timer_cancel(c->timer);
        c->timer = timer;
        c->timer_at = deadline;
    }
    sent.deadline = deadline;
    *p = sent;
    return CX_OK;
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

static yyjson_mut_val *range_json(Outgoing *out, LspRange r) {
    yyjson_mut_val *range = yyjson_mut_obj(out->doc);
    yyjson_mut_obj_add_val(out->doc, range, "start", position_json(out, r.start));
    yyjson_mut_obj_add_val(out->doc, range, "end", position_json(out, r.end));
    return range;
}

// Begins question `id`, `method`, whose params are the JSON text `params`: a
// thing the server sent, sent back as it was. CX_ERR_INVALID_ARG if it cannot
// be read.
static Status begin_with_params(LspClient *c, const char *method, i64 id, Str params,
                                Outgoing *out) {
    yyjson_alc alc = lsp_json_alc(&c->message);
    yyjson_doc *doc;
    char *copy;
    TRY(begin(c, method, id, out));
    TRY(str_to_cstr(&c->message, params, &copy));
    doc = yyjson_read_opts(copy, (size_t)params.len, 0, &alc, NULL);
    if (!doc) return CX_ERR_INVALID_ARG;
    yyjson_mut_obj_remove_key(out->root, "params");
    return yyjson_mut_obj_add_val(out->doc, out->root, "params",
                                  yyjson_val_mut_copy(out->doc, yyjson_doc_get_root(doc)))
               ? CX_OK
               : CX_ERR_OOM;
}

// --- Starting ------------------------------------------------------------------

// The one workspace folder, the root, as the greeting and
// workspace/workspaceFolders both give it.
static yyjson_mut_val *folders_json(const LspClient *c, yyjson_mut_doc *doc) {
    yyjson_mut_val *folders = yyjson_mut_arr(doc), *folder = yyjson_mut_obj(doc);
    Str root_name = path_base(c->root_uri);
    yyjson_mut_obj_add_strn(doc, folder, "uri", (const char *)c->root_uri.ptr,
                            (size_t)c->root_uri.len);
    yyjson_mut_obj_add_strn(doc, folder, "name", (const char *)root_name.ptr,
                            (size_t)root_name.len);
    yyjson_mut_arr_add_val(folders, folder);
    return folders;
}

// What the editor says of symbols, for documents (`hierarchical`: it takes
// them nested) and for the workspace: every kind of symbol there is is shown.
static yyjson_mut_val *symbol_capability(yyjson_mut_doc *doc, bool hierarchical) {
    yyjson_mut_val *can = yyjson_mut_obj(doc), *kind = yyjson_mut_obj(doc);
    yyjson_mut_val *kinds = yyjson_mut_arr(doc);
    int i;
    for (i = LSP_SYMBOL_KIND_FIRST; i <= LSP_SYMBOL_KIND_LAST; i++) {
        yyjson_mut_arr_add_sint(doc, kinds, i);
    }
    yyjson_mut_obj_add_val(doc, kind, "valueSet", kinds);
    yyjson_mut_obj_add_val(doc, can, "symbolKind", kind);
    if (hierarchical) yyjson_mut_obj_add_bool(doc, can, "hierarchicalDocumentSymbolSupport", true);
    return can;
}

static Status send_initialize(LspClient *c) {
    Outgoing out;
    yyjson_mut_val *capabilities, *general, *encodings, *document, *sync, *workspace, *info;
    yyjson_mut_val *hover, *formats, *window, *workspace_edit, *rename;
    yyjson_mut_val *parameter, *information, *signature;
    yyjson_mut_val *completion, *item, *resolve, *properties, *pull;
    i64 id = ++c->next_id;
    int kind;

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
    // Progress is shown in the status line, and settings are answered.
    window = yyjson_mut_obj(out.doc);
    yyjson_mut_obj_add_bool(out.doc, window, "workDoneProgress", true);
    yyjson_mut_obj_add_val(out.doc, capabilities, "window", window);
    workspace = yyjson_mut_obj(out.doc);
    yyjson_mut_obj_add_bool(out.doc, workspace, "configuration", true);
    yyjson_mut_obj_add_bool(out.doc, workspace, "workspaceFolders", true);
    // Edits across files are made, in documents named with their version
    // too, all or none; files are not created, renamed or deleted.
    yyjson_mut_obj_add_bool(out.doc, workspace, "applyEdit", true);
    workspace_edit = yyjson_mut_obj(out.doc);
    yyjson_mut_obj_add_bool(out.doc, workspace_edit, "documentChanges", true);
    yyjson_mut_obj_add_val(out.doc, workspace_edit, "resourceOperations", yyjson_mut_arr(out.doc));
    yyjson_mut_obj_add_str(out.doc, workspace_edit, "failureHandling", "abort");
    yyjson_mut_obj_add_val(out.doc, workspace, "workspaceEdit", workspace_edit);
    yyjson_mut_obj_add_val(out.doc, capabilities, "workspace", workspace);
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
    yyjson_mut_obj_add_val(out.doc, document, "formatting", yyjson_mut_obj(out.doc));
    yyjson_mut_obj_add_val(out.doc, document, "rangeFormatting", yyjson_mut_obj(out.doc));
    yyjson_mut_obj_add_val(out.doc, document, "documentHighlight", yyjson_mut_obj(out.doc));
    yyjson_mut_obj_add_val(out.doc, document, "inlayHint", yyjson_mut_obj(out.doc));
    pull = yyjson_mut_obj(out.doc);
    yyjson_mut_obj_add_bool(out.doc, pull, "relatedDocumentSupport", true);
    yyjson_mut_obj_add_val(out.doc, document, "diagnostic", pull);
    pull = yyjson_mut_obj(out.doc);
    yyjson_mut_obj_add_bool(out.doc, pull, "refreshSupport", true);
    yyjson_mut_obj_add_val(out.doc, workspace, "diagnostics", pull);
    hover = yyjson_mut_obj(out.doc);
    formats = yyjson_mut_arr(out.doc);
    yyjson_mut_arr_add_str(out.doc, formats, "markdown");
    yyjson_mut_arr_add_str(out.doc, formats, "plaintext");
    yyjson_mut_obj_add_val(out.doc, hover, "contentFormat", formats);
    yyjson_mut_obj_add_val(out.doc, document, "hover", hover);
    yyjson_mut_obj_add_val(out.doc, document, "documentSymbol", symbol_capability(out.doc, true));
    yyjson_mut_obj_add_val(out.doc, workspace, "symbol", symbol_capability(out.doc, false));
    rename = yyjson_mut_obj(out.doc);
    yyjson_mut_obj_add_bool(out.doc, rename, "prepareSupport", true);
    yyjson_mut_obj_add_val(out.doc, document, "rename", rename);
    // Labels of parameters may be said as where they lie in the signature's.
    parameter = yyjson_mut_obj(out.doc);
    yyjson_mut_obj_add_bool(out.doc, parameter, "labelOffsetSupport", true);
    information = yyjson_mut_obj(out.doc);
    yyjson_mut_obj_add_val(out.doc, information, "parameterInformation", parameter);
    yyjson_mut_obj_add_bool(out.doc, information, "activeParameterSupport", true);
    signature = yyjson_mut_obj(out.doc);
    yyjson_mut_obj_add_val(out.doc, signature, "signatureInformation", information);
    yyjson_mut_obj_add_val(out.doc, document, "signatureHelp", signature);
    // Completions: snippets (put in without their tab stops), their edits
    // either way, documentation either way, and more of an item asked for
    // when it is selected.
    completion = yyjson_mut_obj(out.doc);
    item = yyjson_mut_obj(out.doc);
    yyjson_mut_obj_add_bool(out.doc, item, "snippetSupport", true);
    yyjson_mut_obj_add_bool(out.doc, item, "insertReplaceSupport", true);
    formats = yyjson_mut_arr(out.doc);
    yyjson_mut_arr_add_str(out.doc, formats, "markdown");
    yyjson_mut_arr_add_str(out.doc, formats, "plaintext");
    yyjson_mut_obj_add_val(out.doc, item, "documentationFormat", formats);
    resolve = yyjson_mut_obj(out.doc);
    properties = yyjson_mut_arr(out.doc);
    yyjson_mut_arr_add_str(out.doc, properties, "documentation");
    yyjson_mut_arr_add_str(out.doc, properties, "detail");
    yyjson_mut_arr_add_str(out.doc, properties, "additionalTextEdits");
    yyjson_mut_obj_add_val(out.doc, resolve, "properties", properties);
    yyjson_mut_obj_add_val(out.doc, item, "resolveSupport", resolve);
    yyjson_mut_obj_add_val(out.doc, completion, "completionItem", item);
    yyjson_mut_obj_add_bool(out.doc, completion, "contextSupport", true);
    yyjson_mut_obj_add_val(out.doc, document, "completion", completion);
    // Code actions as CodeActions of every kind, their `data` kept for
    // resolving them, and their edits asked for then if left out.
    {
        static const char *const ACTION_KINDS[] = {
            "",       "quickfix",       "refactor", "refactor.extract", "refactor.inline",
            "refactor.rewrite", "source", "source.organizeImports"};
        yyjson_mut_val *action = yyjson_mut_obj(out.doc), *literal = yyjson_mut_obj(out.doc);
        yyjson_mut_val *action_kind = yyjson_mut_obj(out.doc), *values = yyjson_mut_arr(out.doc);
        size_t k;
        for (k = 0; k < ARRAY_COUNT(ACTION_KINDS); k++) {
            yyjson_mut_arr_add_str(out.doc, values, ACTION_KINDS[k]);
        }
        yyjson_mut_obj_add_val(out.doc, action_kind, "valueSet", values);
        yyjson_mut_obj_add_val(out.doc, literal, "codeActionKind", action_kind);
        yyjson_mut_obj_add_val(out.doc, action, "codeActionLiteralSupport", literal);
        yyjson_mut_obj_add_bool(out.doc, action, "dataSupport", true);
        resolve = yyjson_mut_obj(out.doc);
        properties = yyjson_mut_arr(out.doc);
        yyjson_mut_arr_add_str(out.doc, properties, "edit");
        yyjson_mut_obj_add_val(out.doc, resolve, "properties", properties);
        yyjson_mut_obj_add_val(out.doc, action, "resolveSupport", resolve);
        yyjson_mut_obj_add_val(out.doc, document, "codeAction", action);
    }
    // Semantic tokens of whole documents, as changes too; one token at a
    // place, none over a line break; those of a server that does not know the
    // editor's types are coloured as the theme names them, or not at all.
    {
        yyjson_mut_val *tokens = yyjson_mut_obj(out.doc), *requests = yyjson_mut_obj(out.doc);
        yyjson_mut_val *full = yyjson_mut_obj(out.doc), *list = yyjson_mut_arr(out.doc);
        size_t k;
        yyjson_mut_obj_add_bool(out.doc, full, "delta", true);
        yyjson_mut_obj_add_val(out.doc, requests, "full", full);
        yyjson_mut_obj_add_bool(out.doc, requests, "range", false);
        yyjson_mut_obj_add_val(out.doc, tokens, "requests", requests);
        for (k = 0; k < ARRAY_COUNT(TOKEN_TYPES); k++) {
            yyjson_mut_arr_add_str(out.doc, list, TOKEN_TYPES[k]);
        }
        yyjson_mut_obj_add_val(out.doc, tokens, "tokenTypes", list);
        list = yyjson_mut_arr(out.doc);
        for (k = 0; k < ARRAY_COUNT(TOKEN_MODIFIERS); k++) {
            yyjson_mut_arr_add_str(out.doc, list, TOKEN_MODIFIERS[k]);
        }
        yyjson_mut_obj_add_val(out.doc, tokens, "tokenModifiers", list);
        list = yyjson_mut_arr(out.doc);
        yyjson_mut_arr_add_str(out.doc, list, "relative");
        yyjson_mut_obj_add_val(out.doc, tokens, "formats", list);
        yyjson_mut_obj_add_bool(out.doc, tokens, "overlappingTokenSupport", false);
        yyjson_mut_obj_add_bool(out.doc, tokens, "multilineTokenSupport", false);
        yyjson_mut_obj_add_bool(out.doc, tokens, "serverCancelSupport", true);
        yyjson_mut_obj_add_bool(out.doc, tokens, "augmentsSyntaxTokens", true);
        yyjson_mut_obj_add_val(out.doc, document, "semanticTokens", tokens);
        tokens = yyjson_mut_obj(out.doc);
        yyjson_mut_obj_add_bool(out.doc, tokens, "refreshSupport", true);
        yyjson_mut_obj_add_val(out.doc, workspace, "semanticTokens", tokens);
    }
    yyjson_mut_obj_add_val(out.doc, document, "callHierarchy", yyjson_mut_obj(out.doc));
    // Code lenses, and asking for them again when the server says to.
    {
        yyjson_mut_val *lens = yyjson_mut_obj(out.doc);
        yyjson_mut_obj_add_val(out.doc, document, "codeLens", yyjson_mut_obj(out.doc));
        yyjson_mut_obj_add_bool(out.doc, lens, "refreshSupport", true);
        yyjson_mut_obj_add_val(out.doc, workspace, "codeLens", lens);
    }
    yyjson_mut_obj_add_val(out.doc, capabilities, "textDocument", document);
    yyjson_mut_obj_add_val(out.doc, out.params, "capabilities", capabilities);
    if (c->settings) {
        yyjson_mut_val *options;
        TRY(lsp_settings_section(out.doc, c->settings, (Str){0}, &options));
        yyjson_mut_obj_add_val(out.doc, out.params, "initializationOptions", options);
    }

    yyjson_mut_obj_add_val(out.doc, out.params, "workspaceFolders", folders_json(c, out.doc));

    TRY(send_doc(c, out.doc));
    return remember(c, (LspPending){.id = id, .kind = PENDING_INITIALIZE});
}

// The first `max` names of `list`, a list of a semantic token legend, copied
// into the client's arena. CX_ERR_INVALID_ARG if it is not a list of strings.
static Status legend_names(LspClient *c, yyjson_val *list, isize max, const Str **out,
                           isize *out_count) {
    isize size = (isize)yyjson_arr_size(list), n = 0;
    Str *names;
    yyjson_val *name;
    size_t index, count;
    *out = NULL;
    *out_count = 0;
    if (!yyjson_is_arr(list)) return CX_ERR_INVALID_ARG;
    names = ARENA_ARRAY(&c->arena, Str, size > 0 ? size : 1);
    if (!names) return CX_ERR_OOM;
    yyjson_arr_foreach(list, index, count, name) {
        if (n == max) break;
        if (!yyjson_is_str(name)) return CX_ERR_INVALID_ARG;
        TRY(str_copy(&c->arena, (Str){(const u8 *)yyjson_get_str(name), (isize)yyjson_get_len(name)},
                     &names[n]));
        n++;
    }
    *out = names;
    *out_count = n;
    return CX_OK;
}

// The server's answer to the greeting: what it can do.
static void on_initialized(LspClient *c, yyjson_val *result) {
    yyjson_val *capabilities = yyjson_obj_get(result, "capabilities");
    yyjson_val *sync = yyjson_obj_get(capabilities, "textDocumentSync"), *save = NULL;
    yyjson_val *formatting = yyjson_obj_get(capabilities, "documentFormattingProvider"), *symbols;
    yyjson_val *rename;
    yyjson_val *completion = yyjson_obj_get(capabilities, "completionProvider");
    Str encoding = json_str(capabilities, "positionEncoding");
    yyjson_val *signature = yyjson_obj_get(capabilities, "signatureHelpProvider"), *trigger;
    Outgoing out;
    i64 change = 0;
    size_t index, max;
    i32 known_at;
    int kind;

    c->encoding =str_eq(encoding, S("utf-8")) ? LSP_ENCODING_UTF8 : LSP_ENCODING_UTF16;
    // How it wants to hear of changes: a number, or an object with the
    // number in it. 0 not at all, 1 the whole text, 2 the changes. Only
    // the object can ask to hear of saves: `true`, or options that say
    // whether the text is wanted too.
    if (yyjson_is_obj(sync)) {
        save = yyjson_obj_get(sync, "save");
        sync = yyjson_obj_get(sync, "change");
    }
    c->save = yyjson_is_obj(save) || yyjson_get_bool(save);
    c->save_text = yyjson_get_bool(yyjson_obj_get(save, "includeText"));
    if (yyjson_is_int(sync)) change = yyjson_get_sint(sync);
    c->sync_none = change == 0;
    c->sync_incremental = change == 2;
    // Either `true` or an object of options means yes.
    for (kind = 0; kind < LSP_LOCATION_KIND_COUNT; kind++) {
        yyjson_val *can = yyjson_obj_get(capabilities, LOCATIONS[kind].server_capability);
        c->can_locate[kind] = yyjson_is_obj(can) || yyjson_get_bool(can);
    }
    c->can_format = yyjson_is_obj(formatting) || yyjson_get_bool(formatting);
    formatting = yyjson_obj_get(capabilities, "documentRangeFormattingProvider");
    c->can_format_range = yyjson_is_obj(formatting) || yyjson_get_bool(formatting);
    c->can_highlight = yyjson_is_obj(yyjson_obj_get(capabilities, "documentHighlightProvider")) ||
                       yyjson_get_bool(yyjson_obj_get(capabilities, "documentHighlightProvider"));
    c->can_hover = yyjson_is_obj(yyjson_obj_get(capabilities, "hoverProvider")) ||
                   yyjson_get_bool(yyjson_obj_get(capabilities, "hoverProvider"));
    c->can_inlay_hint = yyjson_is_obj(yyjson_obj_get(capabilities, "inlayHintProvider")) ||
                        yyjson_get_bool(yyjson_obj_get(capabilities, "inlayHintProvider"));
    symbols = yyjson_obj_get(capabilities, "documentSymbolProvider");
    c->can_document_symbols = yyjson_is_obj(symbols) || yyjson_get_bool(symbols);
    symbols = yyjson_obj_get(capabilities, "workspaceSymbolProvider");
    c->can_workspace_symbols = yyjson_is_obj(symbols) || yyjson_get_bool(symbols);
    rename = yyjson_obj_get(capabilities, "renameProvider");
    c->can_rename = yyjson_is_obj(rename) || yyjson_get_bool(rename);
    c->can_prepare_rename = yyjson_get_bool(yyjson_obj_get(rename, "prepareProvider"));
    // Options only; no server offers it as a bare `true`. Its characters
    // that start or restart a question are kept when they are one code point.
    c->can_signature = yyjson_is_obj(signature);
    c->signature_trigger_count = 0;
    for (kind = 0; kind < 2 && c->can_signature; kind++) {
        yyjson_val *list = yyjson_obj_get(signature, kind == 0 ? "triggerCharacters"
                                                                : "retriggerCharacters");
        yyjson_arr_foreach(list, index, max, trigger) {
            Str text = {(const u8 *)yyjson_get_str(trigger), (isize)yyjson_get_len(trigger)};
            Utf8Decoded d = text.len > 0 ? utf8_decode(text, 0) : (Utf8Decoded){0};
            bool known = false;
            for (known_at = 0; known_at < c->signature_trigger_count; known_at++) {
                known = known || c->signature_triggers[known_at] == d.codepoint;
            }
            if (d.valid && d.len == text.len && !known &&
                c->signature_trigger_count < LSP_TRIGGERS_MAX) {
                c->signature_triggers[c->signature_trigger_count++] = d.codepoint;
            }
        }
    }
    // Completion is offered by options, never by `true`. Its triggers are
    // kept as they are written, of one character or more ("->").
    c->can_complete = yyjson_is_obj(completion);
    c->can_resolve = yyjson_get_bool(yyjson_obj_get(completion, "resolveProvider"));
    c->trigger_count = 0;
    yyjson_arr_foreach(yyjson_obj_get(completion, "triggerCharacters"), index, max, trigger) {
        size_t len = yyjson_get_len(trigger);
        if (yyjson_is_str(trigger) && len > 0 && len < LSP_TRIGGER_BYTES &&
            c->trigger_count < LSP_TRIGGERS_MAX) {
            memcpy(c->triggers[c->trigger_count], yyjson_get_str(trigger), len);
            c->triggers[c->trigger_count++][len] = 0;
        }
    }
    // Code actions: `true`, or options that may say it resolves them.
    {
        yyjson_val *action = yyjson_obj_get(capabilities, "codeActionProvider");
        c->can_code_action = yyjson_is_obj(action) || yyjson_get_bool(action);
        c->can_resolve_code_action = yyjson_get_bool(yyjson_obj_get(action, "resolveProvider"));
    }
    c->commands_len = 0;
    yyjson_arr_foreach(yyjson_obj_get(yyjson_obj_get(capabilities, "executeCommandProvider"),
                                      "commands"),
                       index, max, trigger) {
        size_t len = yyjson_get_len(trigger);
        if (yyjson_is_str(trigger) && len > 0 &&
            c->commands_len + (isize)len + 1 <= LSP_COMMANDS_BYTES) {
            memcpy(c->commands + c->commands_len, yyjson_get_str(trigger), len);
            c->commands_len += (isize)len;
            c->commands[c->commands_len++] = 0;
        }
    }
    {
        yyjson_val *pull = yyjson_obj_get(capabilities, "diagnosticProvider");
        c->can_pull_diagnostics = yyjson_is_obj(pull) || yyjson_get_bool(pull);
    }
    c->can_workspace_diagnostics = yyjson_get_bool(
        yyjson_obj_get(yyjson_obj_get(capabilities, "diagnosticProvider"), "workspaceDiagnostics"));
    // Semantic tokens of whole documents only (not of a range), with a legend
    // that can be read; without one they would mean nothing.
    {
        yyjson_val *tokens = yyjson_obj_get(capabilities, "semanticTokensProvider");
        yyjson_val *full = yyjson_obj_get(tokens, "full");
        yyjson_val *legend = yyjson_obj_get(tokens, "legend");
        yyjson_val *types = yyjson_obj_get(legend, "tokenTypes");
        Status read = CX_OK;
        c->can_tokens = yyjson_is_obj(full) || yyjson_get_bool(full);
        if (c->can_tokens) {
            read = legend_names(c, types, (isize)yyjson_arr_size(types), &c->token_types,
                                &c->token_type_count);
        }
        if (c->can_tokens && read == CX_OK) {
            read = legend_names(c, yyjson_obj_get(legend, "tokenModifiers"), TOKEN_MODIFIERS_MAX,
                                &c->token_modifiers, &c->token_modifier_count);
        }
        if (read != CX_OK) {
            log_write(c->events.log, LOG_WARN, "%s: its semantic tokens are not used: %s",
                      c->name, read == CX_ERR_INVALID_ARG ? "its legend cannot be read"
                                                          : status_name(read));
            c->can_tokens = false;
        }
        c->can_tokens_delta = c->can_tokens && yyjson_get_bool(yyjson_obj_get(full, "delta"));
    }
    c->can_call_hierarchy =
        yyjson_is_obj(yyjson_obj_get(capabilities, "callHierarchyProvider")) ||
        yyjson_get_bool(yyjson_obj_get(capabilities, "callHierarchyProvider"));
    // Code lenses are offered by options only.
    {
        yyjson_val *lens = yyjson_obj_get(capabilities, "codeLensProvider");
        c->can_code_lens = yyjson_is_obj(lens);
        c->can_resolve_code_lens = yyjson_get_bool(yyjson_obj_get(lens, "resolveProvider"));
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

// The answer to a question about where a thing is named in a document: a
// list of DocumentHighlights, or null for none. One with no range is passed
// over; what kind of place each is (read, written) is not wanted.
static void answer_highlights(LspClient *c, LspPending p, yyjson_val *result) {
    isize cap = (isize)yyjson_arr_size(result), count = 0;
    LspRange *items = ARENA_ARRAY(&c->incoming, LspRange, cap > 0 ? cap : 1);
    yyjson_val *item;
    size_t index, max;
    if (!items) {
        p.ranges(p.user, CX_ERR_OOM, NULL, 0, (Str){0});
        return;
    }
    yyjson_arr_foreach(result, index, max, item) {
        yyjson_val *range = yyjson_obj_get(item, "range");
        if (yyjson_is_obj(range)) items[count++] = range_from_json(range);
    }
    p.ranges(p.user, CX_OK, items, count, (Str){0});
}

// The answer to a question about inlay hints: a list of InlayHints, or null
// for none. A label is a string or a list of parts, each with its `value`,
// which are joined in the incoming arena. A hint without a position or a
// label that can be read is passed over.
static void answer_inlay_hints(LspClient *c, LspPending p, yyjson_val *result) {
    isize cap = (isize)yyjson_arr_size(result), count = 0;
    LspInlayHint *items = ARENA_ARRAY(&c->incoming, LspInlayHint, cap > 0 ? cap : 1);
    yyjson_val *item;
    size_t index, max;
    if (!items) {
        p.inlay_hints(p.user, CX_ERR_OOM, NULL, 0, (Str){0});
        return;
    }
    yyjson_arr_foreach(result, index, max, item) {
        yyjson_val *position = yyjson_obj_get(item, "position");
        yyjson_val *line = yyjson_obj_get(position, "line");
        yyjson_val *character = yyjson_obj_get(position, "character");
        yyjson_val *label = yyjson_obj_get(item, "label"), *part;
        LspInlayHint hint = {0};
        size_t k, parts;
        if (!yyjson_is_int(line) || !yyjson_is_int(character) || yyjson_get_sint(line) < 0 ||
            yyjson_get_sint(character) < 0) {
            continue;
        }
        hint.position.line = (isize)yyjson_get_sint(line);
        hint.position.character = (isize)yyjson_get_sint(character);
        if (yyjson_is_str(label)) {
            hint.label = (Str){(const u8 *)yyjson_get_str(label), (isize)yyjson_get_len(label)};
        } else if (yyjson_is_arr(label)) {
            StrBuf joined;
            Status st = CX_OK;
            strbuf_init(&joined, &c->incoming);
            yyjson_arr_foreach(label, k, parts, part) {
                if (st == CX_OK) st = strbuf_append(&joined, json_str(part, "value"));
            }
            if (st != CX_OK) {
                p.inlay_hints(p.user, st, NULL, 0, (Str){0});
                return;
            }
            hint.label = strbuf_str(&joined);
        } else {
            continue;
        }
        hint.kind = (i32)yyjson_get_sint(yyjson_obj_get(item, "kind"));
        hint.padding_left = yyjson_get_bool(yyjson_obj_get(item, "paddingLeft"));
        hint.padding_right = yyjson_get_bool(yyjson_obj_get(item, "paddingRight"));
        items[count++] = hint;
    }
    p.inlay_hints(p.user, CX_OK, items, count, (Str){0});
}

// A list of TextEdits, or null for none, in `a`. CX_ERR_INVALID_ARG, with
// `error` saying why, if it is neither or an edit in it cannot be read: one
// that cannot be read spoils them all, since some of a server's edits
// without the rest would leave the text in a state nobody meant.
static Status edits_from_json(Arena *a, yyjson_val *list, const LspEdit **out, isize *out_count,
                              Str *error) {
    isize cap = (isize)yyjson_arr_size(list), count = 0;
    LspEdit *items = ARENA_ARRAY(a, LspEdit, cap > 0 ? cap : 1);
    yyjson_val *item;
    size_t index, max;
    *out = NULL;
    *out_count = 0;
    if (!items) return CX_ERR_OOM;
    if (list && !yyjson_is_arr(list) && !yyjson_is_null(list)) {
        *error = S("the edits are not a list");
        return CX_ERR_INVALID_ARG;
    }
    yyjson_arr_foreach(list, index, max, item) {
        yyjson_val *range = yyjson_obj_get(item, "range");
        yyjson_val *text = yyjson_obj_get(item, "newText");
        if (!yyjson_is_obj(range) || !yyjson_is_str(text)) {
            *error = S("an edit has no range or no text");
            return CX_ERR_INVALID_ARG;
        }
        items[count].range = range_from_json(range);
        items[count].text = (Str){(const u8 *)yyjson_get_str(text), (isize)yyjson_get_len(text)};
        count++;
    }
    *out = items;
    *out_count = count;
    return CX_OK;
}

// The answer to a question whose answer is edits to one document.
static void answer_edits(LspClient *c, LspPending p, yyjson_val *result) {
    const LspEdit *items;
    isize count;
    Str error = {0};
    Status st = edits_from_json(&c->incoming, result, &items, &count, &error);
    p.edits(p.user, st, items, count, error);
}

// A WorkspaceEdit, in `a`: its `documentChanges` if it has them, else its
// `changes`; null is no edits. CX_ERR_UNSUPPORTED if it would create, rename
// or delete a file, and CX_ERR_INVALID_ARG if it cannot be read, with
// `error` saying which.
static Status workspace_edit_from_json(Arena *a, yyjson_val *value, LspWorkspaceEdit *out,
                                       Str *error) {
    yyjson_val *changes = yyjson_obj_get(value, "documentChanges"), *item, *key;
    isize cap, count = 0, i;
    LspDocumentEdit *documents;
    size_t index, max;
    *out = (LspWorkspaceEdit){0};
    if (!yyjson_is_arr(changes)) changes = yyjson_obj_get(value, "changes");
    cap = (isize)(yyjson_is_arr(changes) ? yyjson_arr_size(changes) : yyjson_obj_size(changes));
    documents = ARENA_ARRAY(a, LspDocumentEdit, cap > 0 ? cap : 1);
    if (!documents) return CX_ERR_OOM;
    if (yyjson_is_arr(changes)) {
        yyjson_arr_foreach(changes, index, max, item) {
            yyjson_val *document = yyjson_obj_get(item, "textDocument");
            yyjson_val *version = yyjson_obj_get(document, "version");
            LspDocumentEdit *d = &documents[count++];
            if (yyjson_obj_get(item, "kind")) {
                Str kind = json_str(item, "kind");
                *error = str_eq(kind, S("create"))   ? S("it would create a file")
                         : str_eq(kind, S("rename")) ? S("it would rename a file")
                         : str_eq(kind, S("delete")) ? S("it would delete a file")
                                                     : S("it would change a file some other way");
                return CX_ERR_UNSUPPORTED;
            }
            d->uri = json_str(document, "uri");
            d->version = yyjson_is_int(version) ? yyjson_get_sint(version) : LSP_VERSION_UNKNOWN;
            TRY(edits_from_json(a, yyjson_obj_get(item, "edits"), &d->edits, &d->count, error));
        }
    } else if (yyjson_is_obj(changes)) {
        yyjson_obj_foreach(changes, index, max, key, item) {
            LspDocumentEdit *d = &documents[count++];
            d->uri = (Str){(const u8 *)yyjson_get_str(key), (isize)yyjson_get_len(key)};
            d->version = LSP_VERSION_UNKNOWN;
            TRY(edits_from_json(a, item, &d->edits, &d->count, error));
        }
    } else if (!yyjson_is_obj(value) && !yyjson_is_null(value)) {
        *error = S("the edit is not a WorkspaceEdit");
        return CX_ERR_INVALID_ARG;
    }
    for (i = 0; i < count; i++) {
        if (documents[i].uri.len == 0) {
            *error = S("an edit names no document");
            return CX_ERR_INVALID_ARG;
        }
    }
    out->documents = documents;
    out->count = count;
    return CX_OK;
}

// The answer to whether a thing can be renamed: null if not; a Range, or
// a range and a placeholder; or {"defaultBehavior": true}, which leaves it
// to the editor.
static void answer_prepare_rename(LspPending p, yyjson_val *result) {
    yyjson_val *range = yyjson_obj_get(result, "range");
    LspRange r = {{0, 0}, {0, 0}};
    if (!yyjson_is_obj(result)) {
        p.prepare_rename(p.user, CX_ERR_NOT_FOUND, NULL, (Str){0}, (Str){0});
        return;
    }
    if (yyjson_obj_get(result, "start")) range = result;
    if (yyjson_is_obj(range)) r = range_from_json(range);
    p.prepare_rename(p.user, CX_OK, yyjson_is_obj(range) ? &r : NULL,
                     json_str(result, "placeholder"), (Str){0});
}

// Nesting past this is not followed: a server that nests so deep is not to
// be trusted with the stack.
#define SYMBOL_DEPTH_MAX 32

// The symbols of `list` and of the children of those that have any, each
// with the name of what holds it, flat, into `items` after the `*count`
// there are; `items` NULL only counts. Each is a DocumentSymbol,
// a SymbolInformation or a WorkspaceSymbol, which differ in where they
// keep their place (and a WorkspaceSymbol may give none).
static void read_symbols(yyjson_val *list, Str container, int depth, LspSymbol *items,
                         isize *count) {
    yyjson_val *item;
    size_t index, max;
    yyjson_arr_foreach(list, index, max, item) {
        Str name = json_str(item, "name");
        yyjson_val *location = yyjson_obj_get(item, "location");
        yyjson_val *children = yyjson_obj_get(item, "children");
        if (!yyjson_is_obj(item) || name.len == 0) continue;
        if (items) {
            LspSymbol *s = &items[*count];
            s->name = name;
            s->container = container.len > 0 ? container : json_str(item, "containerName");
            s->kind = (i32)yyjson_get_sint(yyjson_obj_get(item, "kind"));
            s->uri = json_str(location, "uri");
            s->range = range_from_json(yyjson_is_obj(location)
                                           ? yyjson_obj_get(location, "range")
                                           : yyjson_obj_get(item, "selectionRange"));
        }
        (*count)++;
        if (depth < SYMBOL_DEPTH_MAX && yyjson_is_arr(children)) {
            read_symbols(children, name, depth + 1, items, count);
        }
    }
}

// The answer to a question about symbols: a list, or null for none.
static void answer_symbols(LspClient *c, LspPending p, yyjson_val *result) {
    LspSymbol *items;
    isize count = 0, total = 0;
    if (!yyjson_is_arr(result)) {
        p.symbols(p.user, CX_OK, NULL, 0, (Str){0});
        return;
    }
    read_symbols(result, (Str){0}, 0, NULL, &total);
    items = ARENA_ARRAY(&c->incoming, LspSymbol, total > 0 ? total : 1);
    if (!items) {
        p.symbols(p.user, CX_ERR_OOM, NULL, 0, (Str){0});
        return;
    }
    read_symbols(result, (Str){0}, 0, items, &count);
    p.symbols(p.user, CX_OK, items, count, (Str){0});
}

const char *lsp_symbol_kind_name(i32 kind) {
    static const char *const NAMES[] = {
        "File",     "Module",      "Namespace",  "Package",    "Class",   "Method",   "Property",
        "Field",    "Constructor", "Enum",       "Interface",  "Function", "Variable", "Constant",
        "String",   "Number",      "Boolean",    "Array",      "Object",  "Key",      "Null",
        "EnumMember", "Struct",    "Event",      "Operator",   "TypeParameter"};
    if (kind < LSP_SYMBOL_KIND_FIRST || kind > LSP_SYMBOL_KIND_LAST) return "Symbol";
    return NAMES[kind - LSP_SYMBOL_KIND_FIRST];
}

// One completion item, read into the incoming arena. `edit_range` is the
// range the list says its items replace when they do not say (itemDefaults),
// or NULL. CX_ERR_INVALID_ARG if it has no label or its edits cannot be read.
static Status completion_from_json(LspClient *c, yyjson_val *value, yyjson_val *edit_range,
                                   LspCompletionItem *out) {
    yyjson_val *edit = yyjson_obj_get(value, "textEdit");
    yyjson_val *documentation = yyjson_obj_get(value, "documentation");
    yyjson_val *range = yyjson_is_obj(edit) ? edit : edit_range;
    const LspEdit *extra;
    Str why;
    *out = (LspCompletionItem){0};
    out->label = json_str(value, "label");
    if (out->label.len == 0) return CX_ERR_INVALID_ARG;
    out->filter = json_str(value, "filterText");
    if (out->filter.len == 0) out->filter = out->label;
    out->sort = json_str(value, "sortText");
    if (out->sort.len == 0) out->sort = out->label;
    out->text = json_str(value, "insertText");
    if (out->text.len == 0) out->text = out->label;
    out->snippet = yyjson_get_sint(yyjson_obj_get(value, "insertTextFormat")) == 2;
    // What it replaces: its edit's range, a TextEdit's or the range for
    // inserting of an InsertReplaceEdit; without an edit, the list's default,
    // which is a range or such a pair.
    if (yyjson_is_obj(edit)) {
        out->text = json_str(edit, "newText");
    } else if (edit_range && json_str(value, "textEditText").len > 0) {
        out->text = json_str(value, "textEditText");
    }
    if (yyjson_obj_get(range, "range")) {
        range = yyjson_obj_get(range, "range");
    } else if (yyjson_obj_get(range, "insert")) {
        range = yyjson_obj_get(range, "insert");
    }
    if (yyjson_is_obj(yyjson_obj_get(range, "start"))) {
        out->has_range = true;
        out->range = range_from_json(range);
    }
    TRY(edits_from_json(&c->incoming, yyjson_obj_get(value, "additionalTextEdits"), &extra,
                        &out->extra_count, &why));
    out->extra = extra;
    out->detail = json_str(value, "detail");
    if (yyjson_is_str(documentation)) {
        out->documentation = json_str(value, "documentation");
    } else {
        out->documentation = json_str(documentation, "value");
        out->markdown = str_eq(json_str(documentation, "kind"), S("markdown"));
    }
    if (c->can_resolve) {
        yyjson_alc alc = lsp_json_alc(&c->incoming);
        size_t len = 0;
        char *data = yyjson_val_write_opts(value, 0, &alc, &len, NULL);
        if (!data) return CX_ERR_OOM;
        out->data = (Str){(const u8 *)data, (isize)len};
    }
    return CX_OK;
}

Status lsp_completion_item_copy(Arena *a, const LspCompletionItem *item, LspCompletionItem *out) {
    LspCompletionItem copy = *item;
    LspEdit *extra = ARENA_ARRAY(a, LspEdit, item->extra_count > 0 ? item->extra_count : 1);
    isize i;
    *out = (LspCompletionItem){0};
    if (!extra) return CX_ERR_OOM;
    TRY(str_copy(a, item->label, &copy.label));
    TRY(str_copy(a, item->filter, &copy.filter));
    TRY(str_copy(a, item->sort, &copy.sort));
    TRY(str_copy(a, item->text, &copy.text));
    TRY(str_copy(a, item->detail, &copy.detail));
    TRY(str_copy(a, item->documentation, &copy.documentation));
    TRY(str_copy(a, item->data, &copy.data));
    for (i = 0; i < item->extra_count; i++) {
        extra[i].range = item->extra[i].range;
        TRY(str_copy(a, item->extra[i].text, &extra[i].text));
    }
    copy.extra = extra;
    *out = copy;
    return CX_OK;
}

// The answer to a question about completions: a list of items, or a
// CompletionList with them, or null for none; to completionItem/resolve,
// the one item.
static void answer_completion(LspClient *c, LspPending p, yyjson_val *result) {
    yyjson_val *list = result, *edit_range = NULL, *value;
    bool incomplete = false;
    isize count = 0;
    LspCompletionItem *items;
    size_t index, max;
    Status st = CX_OK;
    if (p.kind == PENDING_RESOLVE) {
        LspCompletionItem item;
        st = completion_from_json(c, result, NULL, &item);
        p.completion(p.user, st, st == CX_OK ? &item : NULL, st == CX_OK ? 1 : 0, false,
                     st == CX_ERR_INVALID_ARG ? S("the item cannot be read") : (Str){0});
        return;
    }
    if (yyjson_is_obj(result)) {
        list = yyjson_obj_get(result, "items");
        incomplete = yyjson_get_bool(yyjson_obj_get(result, "isIncomplete"));
        edit_range = yyjson_obj_get(yyjson_obj_get(result, "itemDefaults"), "editRange");
    }
    items = ARENA_ARRAY(&c->incoming, LspCompletionItem, yyjson_arr_size(list) + 1);
    if (!items) st = CX_ERR_OOM;
    yyjson_arr_foreach(list, index, max, value) {
        if (st == CX_OK) st = completion_from_json(c, value, edit_range, &items[count++]);
    }
    if (st != CX_OK) count = 0;
    p.completion(p.user, st, items, count, incomplete,
                 st == CX_ERR_INVALID_ARG ? S("an item cannot be read") : (Str){0});
}

// One MarkedString, as Markdown: a string is Markdown already; a language and
// a value is code, and becomes a fenced block. Anything else adds nothing.
static Status append_marked(StrBuf *out, yyjson_val *marked) {
    Str language = json_str(marked, "language");
    if (yyjson_is_str(marked)) {
        return strbuf_append(out, (Str){(const u8 *)yyjson_get_str(marked),
                                        (isize)yyjson_get_len(marked)});
    }
    if (!yyjson_is_obj(marked)) return CX_OK;
    TRY(strbuf_appendf(out, "```%.*s\n", (int)language.len, (const char *)language.ptr));
    TRY(strbuf_append(out, json_str(marked, "value")));
    return strbuf_append(out, S("\n```"));
}

// The answer to a hover question: MarkupContent, or the older forms (a
// MarkedString, or a list of them, which are joined by blank lines), or
// nothing at all.
static void answer_hover(LspClient *c, LspPending p, yyjson_val *result) {
    yyjson_val *contents = yyjson_obj_get(result, "contents"), *item;
    Str kind = json_str(contents, "kind");
    StrBuf text;
    Status st = CX_OK;
    size_t index, max;
    if (kind.len > 0) {
        p.hover(p.user, CX_OK, json_str(contents, "value"), str_eq(kind, S("markdown")), (Str){0});
        return;
    }
    strbuf_init(&text, &c->incoming);
    if (yyjson_is_arr(contents)) {
        yyjson_arr_foreach(contents, index, max, item) {
            if (st == CX_OK && text.len > 0) st = strbuf_append(&text, S("\n\n"));
            if (st == CX_OK) st = append_marked(&text, item);
        }
    } else {
        st = append_marked(&text, contents);
    }
    p.hover(p.user, st, st == CX_OK ? strbuf_str(&text) : (Str){0}, true, (Str){0});
}

// The answer to a signature help question: the signature the server thinks
// is meant, and the stretch of its label that is the parameter being
// written, wherever it says that (an offset pair into the label, or its
// text). The parameter is the signature's own if it names one, else the
// answer's, else the first; one outside the list, or null, is none.
static void answer_signature(LspClient *c, LspPending p, yyjson_val *result) {
    yyjson_val *list = yyjson_obj_get(result, "signatures");
    yyjson_val *which = yyjson_obj_get(result, "activeSignature"), *signature, *active, *label;
    isize count = (isize)yyjson_arr_size(list), index = 0, parameter = 0;
    LspSignature out = {0};
    if (yyjson_is_int(which)) index = (isize)yyjson_get_sint(which);
    if (index < 0 || index >= count) index = 0;
    signature = yyjson_arr_get(list, (size_t)index);
    out.label = json_str(signature, "label");
    if (count == 0 || out.label.len == 0) {
        p.signature(p.user, CX_OK, NULL, (Str){0});
        return;
    }
    out.index = index;
    out.count = count;
    active = yyjson_obj_get(signature, "activeParameter");
    if (!active) active = yyjson_obj_get(result, "activeParameter");
    if (yyjson_is_int(active)) parameter = (isize)yyjson_get_sint(active);
    if (yyjson_is_null(active)) parameter = -1;
    label = yyjson_obj_get(yyjson_arr_get(yyjson_obj_get(signature, "parameters"),
                                          parameter >= 0 ? (size_t)parameter : SIZE_MAX),
                           "label");
    if (yyjson_is_str(label)) {
        Str text = {(const u8 *)yyjson_get_str(label), (isize)yyjson_get_len(label)};
        isize at = str_find(out.label, text);
        if (at >= 0) {
            out.active_from = at;
            out.active_to = at + text.len;
        }
    } else if (yyjson_is_arr(label) && yyjson_arr_size(label) == 2) {
        isize from = (isize)yyjson_get_sint(yyjson_arr_get(label, 0));
        isize to = (isize)yyjson_get_sint(yyjson_arr_get(label, 1));
        if (to > from) {
            out.active_from = lsp_units_to_bytes(out.label, from, c->encoding);
            out.active_to = lsp_units_to_bytes(out.label, to, c->encoding);
        }
    }
    p.signature(p.user, CX_OK, &out, (Str){0});
}

// One code action, read into the incoming arena: a CodeAction, or a bare
// Command, whose `command` is the command's name rather than a Command.
// CX_ERR_INVALID_ARG if it has no title.
static Status code_action_from_json(LspClient *c, yyjson_val *value, LspCodeAction *out) {
    yyjson_alc alc = lsp_json_alc(&c->incoming);
    yyjson_val *command = yyjson_obj_get(value, "command");
    size_t len = 0;
    char *json;
    *out = (LspCodeAction){0};
    out->title = json_str(value, "title");
    if (out->title.len == 0) return CX_ERR_INVALID_ARG;
    out->disabled = yyjson_is_obj(yyjson_obj_get(value, "disabled"));
    out->has_edit = yyjson_is_obj(yyjson_obj_get(value, "edit"));
    out->has_command = yyjson_is_str(command) || yyjson_is_str(yyjson_obj_get(command, "command"));
    json = yyjson_val_write_opts(value, 0, &alc, &len, NULL);
    if (!json) return CX_ERR_OOM;
    out->json = (Str){(const u8 *)json, (isize)len};
    return CX_OK;
}

// The answer to a question about code actions: a list, or null for none; to
// codeAction/resolve, the one action.
static void answer_code_actions(LspClient *c, LspPending p, yyjson_val *result) {
    LspCodeAction *items;
    yyjson_val *value;
    size_t index, max;
    isize count = 0;
    Status st = CX_OK;
    if (p.kind == PENDING_CODE_ACTION_RESOLVE) {
        LspCodeAction action;
        st = code_action_from_json(c, result, &action);
        p.code_actions(p.user, st, st == CX_OK ? &action : NULL, st == CX_OK ? 1 : 0,
                       st == CX_ERR_INVALID_ARG ? S("the action cannot be read") : (Str){0});
        return;
    }
    items = ARENA_ARRAY(&c->incoming, LspCodeAction, yyjson_arr_size(result) + 1);
    if (!items) st = CX_ERR_OOM;
    yyjson_arr_foreach(result, index, max, value) {
        Status one = st == CX_OK ? code_action_from_json(c, value, &items[count]) : st;
        if (one == CX_OK) {
            count++;
        } else if (one != CX_ERR_INVALID_ARG) {
            st = one;
        }
    }
    if (st != CX_OK) count = 0;
    p.code_actions(p.user, st, items, count, (Str){0});
}

// A diagnostic's relatedInformation, a list of {location, message}, kept in
// `a`: the first LSP_RELATED_MAX of them. Nothing if it is absent. A list
// that is not one, or with an entry that has no place or message, is
// CX_ERR_INVALID_ARG, and nothing is kept of it.
static Status related_from_json(Arena *a, yyjson_val *list, const LspRelated **out,
                                isize *out_count) {
    LspRelated *items;
    isize count = 0;
    yyjson_val *item;
    size_t index, max;
    *out = NULL;
    *out_count = 0;
    if (!list) return CX_OK;
    if (!yyjson_is_arr(list)) return CX_ERR_INVALID_ARG;
    items = ARENA_ARRAY(a, LspRelated, LSP_RELATED_MAX);
    if (!items) return CX_ERR_OOM;
    yyjson_arr_foreach(list, index, max, item) {
        if (count == LSP_RELATED_MAX) break;
        items[count].message = json_str(item, "message");
        if (!yyjson_is_obj(item) || !location_from_json(yyjson_obj_get(item, "location"),
                                                        &items[count].location)) {
            return CX_ERR_INVALID_ARG;
        }
        count++;
    }
    *out = items;
    *out_count = count;
    return CX_OK;
}

// A list of Diagnostics, as a report on a document holds them, read into the
// incoming arena. One with no range is passed over; so is related
// information that cannot be read, and the diagnostic kept.
static Status diagnostics_from_json(LspClient *c, yyjson_val *list, LspDiagnostic **out,
                                    isize *out_count) {
    isize cap = (isize)yyjson_arr_size(list), count = 0;
    LspDiagnostic *items = ARENA_ARRAY(&c->incoming, LspDiagnostic, cap > 0 ? cap : 1);
    yyjson_val *item;
    size_t index, max;
    *out = NULL;
    *out_count = 0;
    if (!items) return CX_ERR_OOM;
    yyjson_arr_foreach(list, index, max, item) {
        yyjson_val *range = yyjson_obj_get(item, "range");
        yyjson_val *severity = yyjson_obj_get(item, "severity");
        yyjson_val *code = yyjson_obj_get(item, "code");
        yyjson_val *data = yyjson_obj_get(item, "data");
        yyjson_val *tag, *tags = yyjson_obj_get(item, "tags");
        size_t tag_index, tag_max;
        i64 level = yyjson_is_int(severity) ? yyjson_get_sint(severity) : 0;
        Status dropped;
        if (!yyjson_is_obj(range)) continue;
        items[count].code = json_str(item, "code");
        items[count].code_number = yyjson_is_int(code);
        if (yyjson_is_int(code)) {
            // A number is kept as its digits.
            u8 digits[NUMBER_FORMAT_MAX];
            isize n = number_format_i64(yyjson_get_sint(code), digits);
            if (str_copy(&c->incoming, (Str){digits, n}, &items[count].code) != CX_OK) {
                items[count].code = (Str){0};
            }
        }
        items[count].data = (Str){0};
        if (data) {
            yyjson_alc alc = lsp_json_alc(&c->incoming);
            size_t len = 0;
            char *text = yyjson_val_write_opts(data, 0, &alc, &len, NULL);
            if (!text) return CX_ERR_OOM;
            items[count].data = (Str){(const u8 *)text, (isize)len};
        }
        items[count].unnecessary = items[count].deprecated = false;
        yyjson_arr_foreach(tags, tag_index, tag_max, tag) {
            if (yyjson_is_int(tag) && yyjson_get_sint(tag) == 1) items[count].unnecessary = true;
            if (yyjson_is_int(tag) && yyjson_get_sint(tag) == 2) items[count].deprecated = true;
        }
        // A list that cannot be read is left empty, and the report is kept.
        dropped = related_from_json(&c->incoming, yyjson_obj_get(item, "relatedInformation"),
                                    &items[count].related, &items[count].related_count);
        (void)dropped;
        items[count].range = range_from_json(range);
        // A diagnostic with no severity is for the client to weigh: an error.
        items[count].severity =
            level >= LSP_ERROR && level <= LSP_HINT ? (LspSeverity)level : LSP_ERROR;
        items[count].message = json_str(item, "message");
        items[count].source = json_str(item, "source");
        count++;
    }
    *out = items;
    *out_count = count;
    return CX_OK;
}

// The answer to a question about what is wrong across the project: a report
// whose `items` are each a whole report on a document ("kind": "full") or one
// that says nothing has changed, which is passed over, as is one that names no
// document. CX_ERR_INVALID_ARG if there is no list of them.
static void answer_workspace_diagnostics(LspClient *c, LspPending p, yyjson_val *result) {
    yyjson_val *list = yyjson_obj_get(result, "items"), *item;
    isize cap = (isize)yyjson_arr_size(list), count = 0;
    LspDocumentDiagnostics *documents =
        ARENA_ARRAY(&c->incoming, LspDocumentDiagnostics, cap > 0 ? cap : 1);
    size_t index, max;
    Status st = !yyjson_is_arr(list) ? CX_ERR_INVALID_ARG : documents ? CX_OK : CX_ERR_OOM;
    yyjson_arr_foreach(list, index, max, item) {
        LspDiagnostic *items;
        Str uri = json_str(item, "uri");
        if (st != CX_OK || uri.len == 0 || !str_eq(json_str(item, "kind"), S("full"))) continue;
        st = diagnostics_from_json(c, yyjson_obj_get(item, "items"), &items,
                                   &documents[count].count);
        documents[count].uri = uri;
        documents[count++].items = items;
    }
    if (st != CX_OK) count = 0;
    p.workspace_diagnostics(p.user, st, documents, count,
                            st == CX_ERR_INVALID_ARG ? S("the answer cannot be read") : (Str){0});
}

// The answer to a question about what is wrong with one document: a report
// that is whole ("full") or says nothing has changed ("unchanged"), with, for
// a server that knows of others, whole reports on those under
// `relatedDocuments`, by their names. CX_ERR_INVALID_ARG if it is neither.
static void answer_diagnostic(LspClient *c, LspPending p, yyjson_val *result) {
    Str kind = json_str(result, "kind");
    Str result_id = json_str(result, "resultId");
    yyjson_val *related = yyjson_obj_get(result, "relatedDocuments"), *key, *report;
    LspDocumentDiagnostics *documents = NULL;
    LspDiagnostic *items = NULL;
    isize count = 0, document_count = 0;
    bool unchanged = str_eq(kind, S("unchanged"));
    Status st = unchanged || str_eq(kind, S("full")) ? CX_OK : CX_ERR_INVALID_ARG;
    yyjson_obj_iter iter;

    if (st == CX_OK && !unchanged) {
        st = diagnostics_from_json(c, yyjson_obj_get(result, "items"), &items, &count);
    }
    if (st == CX_OK && yyjson_is_obj(related)) {
        isize room = (isize)yyjson_obj_size(related);
        documents = ARENA_ARRAY(&c->incoming, LspDocumentDiagnostics, room > 0 ? room : 1);
        if (!documents) st = CX_ERR_OOM;
    }
    iter = yyjson_obj_iter_with(related);
    for (key = documents ? yyjson_obj_iter_next(&iter) : NULL; st == CX_OK && key;
         key = yyjson_obj_iter_next(&iter)) {
        LspDiagnostic *listed;
        report = yyjson_obj_iter_get_val(key);
        if (!str_eq(json_str(report, "kind"), S("full"))) continue;
        st = diagnostics_from_json(c, yyjson_obj_get(report, "items"), &listed,
                                   &documents[document_count].count);
        documents[document_count].uri = (Str){(const u8 *)yyjson_get_str(key),
                                              (isize)yyjson_get_len(key)};
        documents[document_count++].items = listed;
    }
    if (st != CX_OK) {
        items = NULL;
        count = 0;
        document_count = 0;
    }
    p.diagnostic_report(p.user, st, unchanged, st == CX_OK ? result_id : (Str){0}, items, count,
                        documents, document_count,
                        st == CX_ERR_INVALID_ARG ? S("the answer cannot be read") : (Str){0});
}

// The numbers of `list`, each a whole number of 32 bits, in the incoming
// arena. CX_ERR_INVALID_ARG if it is not a list of such numbers.
static Status token_numbers(LspClient *c, yyjson_val *list, const u32 **out, isize *out_count) {
    isize size = (isize)yyjson_arr_size(list), n = 0;
    u32 *numbers = ARENA_ARRAY(&c->incoming, u32, size > 0 ? size : 1);
    yyjson_val *number;
    size_t index, max;
    *out = NULL;
    *out_count = 0;
    if (!yyjson_is_arr(list)) return CX_ERR_INVALID_ARG;
    if (!numbers) return CX_ERR_OOM;
    yyjson_arr_foreach(list, index, max, number) {
        if (!yyjson_is_uint(number) || yyjson_get_uint(number) > 0xFFFFFFFFU) {
            return CX_ERR_INVALID_ARG;
        }
        numbers[n++] = (u32)yyjson_get_uint(number);
    }
    *out = numbers;
    *out_count = n;
    return CX_OK;
}

// The answer to a question about semantic tokens: all of them
// (SemanticTokens), changes to an earlier answer (SemanticTokensDelta), or
// null for none.
static void answer_tokens(LspClient *c, LspPending p, yyjson_val *result) {
    LspTokensAnswer answer = {0};
    yyjson_val *edits = yyjson_obj_get(result, "edits"), *edit;
    size_t index, max;
    Status st = CX_OK;
    answer.result_id = json_str(result, "resultId");
    if (yyjson_is_arr(edits)) {
        isize size = (isize)yyjson_arr_size(edits);
        LspTokenEdit *items = ARENA_ARRAY(&c->incoming, LspTokenEdit, size > 0 ? size : 1);
        answer.delta = true;
        answer.edits = items;
        if (!items) st = CX_ERR_OOM;
        yyjson_arr_foreach(edits, index, max, edit) {
            yyjson_val *start = yyjson_obj_get(edit, "start");
            yyjson_val *deleted = yyjson_obj_get(edit, "deleteCount");
            yyjson_val *data = yyjson_obj_get(edit, "data");
            LspTokenEdit *e = items ? &items[answer.edit_count] : NULL;
            if (st != CX_OK) break;
            if (!yyjson_is_uint(start) || !yyjson_is_uint(deleted) ||
                yyjson_get_uint(start) > 0xFFFFFFFFU || yyjson_get_uint(deleted) > 0xFFFFFFFFU) {
                st = CX_ERR_INVALID_ARG;
                break;
            }
            *e = (LspTokenEdit){(isize)yyjson_get_uint(start), (isize)yyjson_get_uint(deleted),
                                NULL, 0};
            if (data) st = token_numbers(c, data, &e->data, &e->count);
            answer.edit_count++;
        }
    } else if (!yyjson_is_null(result)) {
        st = token_numbers(c, yyjson_obj_get(result, "data"), &answer.data, &answer.count);
    }
    p.tokens(p.user, st, st == CX_OK ? &answer : NULL,
             st == CX_ERR_INVALID_ARG ? S("the answer cannot be read") : (Str){0});
}

// One CallHierarchyItem, read into the incoming arena. CX_ERR_INVALID_ARG if
// it has no name or no document.
static Status call_item_from_json(LspClient *c, yyjson_val *value, LspCallItem *out) {
    yyjson_alc alc = lsp_json_alc(&c->incoming);
    size_t len = 0;
    char *json;
    *out = (LspCallItem){0};
    out->name = json_str(value, "name");
    out->uri = json_str(value, "uri");
    if (out->name.len == 0 || out->uri.len == 0) return CX_ERR_INVALID_ARG;
    out->kind = (i32)yyjson_get_sint(yyjson_obj_get(value, "kind"));
    out->detail = json_str(value, "detail");
    out->range = range_from_json(yyjson_obj_get(value, "range"));
    out->selection = range_from_json(yyjson_obj_get(value, "selectionRange"));
    json = yyjson_val_write_opts(value, 0, &alc, &len, NULL);
    if (!json) return CX_ERR_OOM;
    out->json = (Str){(const u8 *)json, (isize)len};
    return CX_OK;
}

// The answer to a question about calls: a list, or null for none. Of the
// item at a place, CallHierarchyItems; of calls, each the item that calls
// ("from") or is called ("to") with the places of the calls ("fromRanges").
static void answer_calls(LspClient *c, LspPending p, yyjson_val *result) {
    isize size = (isize)yyjson_arr_size(result), count = 0;
    LspCall *items = ARENA_ARRAY(&c->incoming, LspCall, size > 0 ? size : 1);
    const char *key = p.kind == PENDING_INCOMING_CALLS   ? "from"
                      : p.kind == PENDING_OUTGOING_CALLS ? "to"
                                                         : NULL;
    yyjson_val *value;
    size_t index, max;
    Status st = items ? CX_OK : CX_ERR_OOM;
    yyjson_arr_foreach(result, index, max, value) {
        yyjson_val *ranges = yyjson_obj_get(value, "fromRanges"), *range;
        LspRange *places;
        size_t k, places_max;
        isize n = 0;
        Status one = st == CX_OK ? call_item_from_json(c, key ? yyjson_obj_get(value, key) : value,
                                                       &items[count].item)
                                 : st;
        if (one == CX_ERR_INVALID_ARG) continue;
        st = one;
        if (st != CX_OK) continue;
        places = ARENA_ARRAY(&c->incoming, LspRange, yyjson_arr_size(ranges) + 1);
        if (!places) {
            st = CX_ERR_OOM;
            continue;
        }
        yyjson_arr_foreach(ranges, k, places_max, range) {
            if (yyjson_is_obj(range)) places[n++] = range_from_json(range);
        }
        items[count].ranges = places;
        items[count++].range_count = n;
    }
    if (st != CX_OK) count = 0;
    p.calls(p.user, st, items, count, (Str){0});
}

// One CodeLens, read into the incoming arena. CX_ERR_INVALID_ARG if its
// range's start is not two whole numbers of 0 or more, or it has a command
// without a title.
static Status code_lens_from_json(LspClient *c, yyjson_val *value, LspCodeLens *out) {
    yyjson_alc alc = lsp_json_alc(&c->incoming);
    yyjson_val *range = yyjson_obj_get(value, "range");
    yyjson_val *start = yyjson_obj_get(range, "start");
    yyjson_val *line = yyjson_obj_get(start, "line");
    yyjson_val *character = yyjson_obj_get(start, "character");
    yyjson_val *command = yyjson_obj_get(value, "command");
    size_t len = 0;
    char *json;
    *out = (LspCodeLens){0};
    if (!yyjson_is_int(line) || !yyjson_is_int(character) || yyjson_get_sint(line) < 0 ||
        yyjson_get_sint(character) < 0) {
        return CX_ERR_INVALID_ARG;
    }
    out->range = range_from_json(range);
    out->has_command = yyjson_is_obj(command);
    out->title = json_str(command, "title");
    if (out->has_command && out->title.len == 0) return CX_ERR_INVALID_ARG;
    json = yyjson_val_write_opts(value, 0, &alc, &len, NULL);
    if (!json) return CX_ERR_OOM;
    out->json = (Str){(const u8 *)json, (isize)len};
    return CX_OK;
}

// The answer to a question about code lenses: a list, or null for none; to
// codeLens/resolve, the one lens, which must now have a command.
static void answer_code_lenses(LspClient *c, LspPending p, yyjson_val *result) {
    isize size = (isize)yyjson_arr_size(result), count = 0;
    LspCodeLens *items;
    yyjson_val *value;
    size_t index, max;
    Status st = CX_OK;
    if (p.kind == PENDING_CODE_LENS_RESOLVE) {
        LspCodeLens lens;
        st = code_lens_from_json(c, result, &lens);
        if (st == CX_OK && !lens.has_command) st = CX_ERR_INVALID_ARG;
        p.code_lenses(p.user, st, st == CX_OK ? &lens : NULL, st == CX_OK ? 1 : 0,
                      st == CX_ERR_INVALID_ARG ? S("the lens it gave back has no command")
                                               : (Str){0});
        return;
    }
    items = ARENA_ARRAY(&c->incoming, LspCodeLens, size > 0 ? size : 1);
    if (!items) st = CX_ERR_OOM;
    yyjson_arr_foreach(result, index, max, value) {
        Status one = st == CX_OK ? code_lens_from_json(c, value, &items[count]) : st;
        if (one == CX_OK) {
            count++;
        } else if (one != CX_ERR_INVALID_ARG) {
            st = one;
        }
    }
    if (st != CX_OK) count = 0;
    p.code_lenses(p.user, st, items, count, (Str){0});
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
    if (c->timer && lsp_client_pending(c) == 0) {
        loop_timer_cancel(c->timer);
        c->timer = NULL;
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
        // It has put its affairs in order; now it may go, and has as long
        // to go as it had to answer. If it cannot be told, it is ended.
        Outgoing out;
        if (begin(c, "exit", 0, &out) == CX_OK && send_doc(c, out.doc) == CX_OK &&
            remember(c, (LspPending){.id = ++c->next_id, .kind = PENDING_EXIT}) == CX_OK) {
            process_close_input(c->process);
        } else if (c->process) {
            process_kill(c->process);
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
    case PENDING_EDITS:
        if (error) {
            p.edits(p.user, CX_ERR_IO, NULL, 0, error_text);
        } else {
            answer_edits(c, p, result);
        }
        break;
    case PENDING_HOVER:
        if (error) {
            p.hover(p.user, CX_ERR_IO, (Str){0}, false, error_text);
        } else {
            answer_hover(c, p, result);
        }
        break;
    case PENDING_SYMBOLS:
        if (error) {
            p.symbols(p.user, CX_ERR_IO, NULL, 0, error_text);
        } else {
            answer_symbols(c, p, result);
        }
        break;
    case PENDING_RENAME: {
        LspWorkspaceEdit edit;
        Status st = error ? CX_ERR_IO
                          : workspace_edit_from_json(&c->incoming, result, &edit, &error_text);
        p.workspace_edit(p.user, st, st == CX_OK ? &edit : NULL, error_text);
        break;
    }
    case PENDING_PREPARE_RENAME:
        if (error) {
            p.prepare_rename(p.user, CX_ERR_IO, NULL, (Str){0}, error_text);
        } else {
            answer_prepare_rename(p, result);
        }
        break;
    case PENDING_SIGNATURE:
        if (error) {
            p.signature(p.user, CX_ERR_IO, NULL, error_text);
        } else {
            answer_signature(c, p, result);
        }
        break;
    case PENDING_COMPLETION:
    case PENDING_RESOLVE:
        if (error) {
            p.completion(p.user, CX_ERR_IO, NULL, 0, false, error_text);
        } else {
            answer_completion(c, p, result);
        }
        break;
    case PENDING_HIGHLIGHT:
        if (error) {
            p.ranges(p.user, CX_ERR_IO, NULL, 0, error_text);
        } else {
            answer_highlights(c, p, result);
        }
        break;
    case PENDING_CODE_ACTIONS:
    case PENDING_CODE_ACTION_RESOLVE:
        if (error) {
            p.code_actions(p.user, CX_ERR_IO, NULL, 0, error_text);
        } else {
            answer_code_actions(c, p, result);
        }
        break;
    case PENDING_EXECUTE: p.done(p.user, error ? CX_ERR_IO : CX_OK, error_text); break;
    case PENDING_INLAY_HINTS:
        if (error) {
            p.inlay_hints(p.user, CX_ERR_IO, NULL, 0, error_text);
        } else {
            answer_inlay_hints(c, p, result);
        }
        break;
    case PENDING_WORKSPACE_DIAGNOSTICS:
        if (error) {
            p.workspace_diagnostics(p.user, CX_ERR_IO, NULL, 0, error_text);
        } else {
            answer_workspace_diagnostics(c, p, result);
        }
        break;
    case PENDING_DIAGNOSTIC:
        if (error) {
            // ServerCancelled (-32802), with `retriggerRequest`: the server
            // could not answer now and wants to be asked again.
            bool retrigger = yyjson_get_sint(yyjson_obj_get(error, "code")) == -32802 &&
                             yyjson_get_bool(yyjson_obj_get(yyjson_obj_get(error, "data"),
                                                            "retriggerRequest"));
            p.diagnostic_report(p.user, retrigger ? CX_ERR_RETRY : CX_ERR_IO, false, (Str){0}, NULL,
                                0, NULL, 0, error_text);
        } else {
            answer_diagnostic(c, p, result);
        }
        break;
    case PENDING_TOKENS:
        if (error) {
            p.tokens(p.user, CX_ERR_IO, NULL, error_text);
        } else {
            answer_tokens(c, p, result);
        }
        break;
    case PENDING_PREPARE_CALLS:
    case PENDING_INCOMING_CALLS:
    case PENDING_OUTGOING_CALLS:
        if (error) {
            p.calls(p.user, CX_ERR_IO, NULL, 0, error_text);
        } else {
            answer_calls(c, p, result);
        }
        break;
    case PENDING_CODE_LENS:
    case PENDING_CODE_LENS_RESOLVE:
        if (error) {
            p.code_lenses(p.user, CX_ERR_IO, NULL, 0, error_text);
        } else {
            answer_code_lenses(c, p, result);
        }
        break;
    case PENDING_RAW:
        if (error) {
            p.raw(p.user, CX_ERR_IO, (Str){0}, error_text);
        } else if (!result) {
            p.raw(p.user, CX_OK, S("null"), (Str){0});
        } else {
            yyjson_alc alc = lsp_json_alc(&c->incoming);
            size_t len = 0;
            char *text = yyjson_val_write_opts(result, 0, &alc, &len, NULL);
            if (!text) {
                p.raw(p.user, CX_ERR_OOM, (Str){0}, (Str){0});
            } else {
                p.raw(p.user, CX_OK, (Str){(const u8 *)text, (isize)len}, (Str){0});
            }
        }
        break;
    default: // an answer to nothing (given up on, or never asked): passed over
        log_write(c->events.log, LOG_DEBUG, "%s answered question %lld, which nothing waits for",
                  c->name, (long long)yyjson_get_sint(id));
        break;
    }
}

static void on_diagnostics(LspClient *c, yyjson_val *params) {
    Str uri = json_str(params, "uri");
    yyjson_val *version = yyjson_obj_get(params, "version");
    LspDiagnostic *items;
    isize count;
    Status st;

    if (!c->events.diagnostics || uri.len == 0) return;
    st = diagnostics_from_json(c, yyjson_obj_get(params, "diagnostics"), &items, &count);
    if (st != CX_OK) {
        log_write(c->events.log, LOG_ERROR, "diagnostics from %s were dropped: %s", c->name,
                  status_name(st));
        return;
    }
    c->events.diagnostics(c->events.user, c, uri,
                          yyjson_is_int(version) ? yyjson_get_sint(version) : LSP_VERSION_UNKNOWN,
                          items, count);
}

// The server asks something of the editor. It is owed an answer, even
// when the answer is that the editor does not do that.
static void on_request(LspClient *c, yyjson_val *message, Str method) {
    yyjson_mut_doc *doc;
    yyjson_mut_val *root;
    yyjson_val *params = yyjson_obj_get(message, "params");
    bool is_edit = str_eq(method, S("workspace/applyEdit"));
    Err why = {.msg = "celix applies no edits here"};
    Status st = CX_ERR_UNSUPPORTED;

    // The editor makes the edits, or not, before the answer is begun: what
    // it does meanwhile may send messages of its own.
    if (is_edit && c->events.apply_edit) {
        LspWorkspaceEdit edit;
        Str error = {0};
        st = workspace_edit_from_json(&c->incoming, yyjson_obj_get(params, "edit"), &edit, &error);
        st = c->events.apply_edit(c->events.user, c, st, st == CX_OK ? &edit : NULL, error, &why);
    }
    if (start_message(c, &doc, &root) != CX_OK) return;
    yyjson_mut_obj_add_val(doc, root, "id",
                           yyjson_val_mut_copy(doc, yyjson_obj_get(message, "id")));
    if (str_eq(method, S("workspace/configuration"))) {
        // The part of the language's settings that each section names.
        yyjson_mut_val *answers = yyjson_mut_arr(doc);
        yyjson_val *item;
        size_t index, max;
        yyjson_arr_foreach(yyjson_obj_get(params, "items"), index, max, item) {
            yyjson_mut_val *section;
            if (lsp_settings_section(doc, c->settings, json_str(item, "section"), &section) !=
                    CX_OK ||
                !yyjson_mut_arr_add_val(answers, section)) {
                return;
            }
        }
        yyjson_mut_obj_add_val(doc, root, "result", answers);
    } else if (str_eq(method, S("workspace/workspaceFolders"))) {
        yyjson_mut_obj_add_val(doc, root, "result", folders_json(c, doc));
    } else if (is_edit) {
        yyjson_mut_val *result = yyjson_mut_obj(doc);
        yyjson_mut_obj_add_bool(doc, result, "applied", st == CX_OK);
        if (st != CX_OK) yyjson_mut_obj_add_str(doc, result, "failureReason", why.msg);
        yyjson_mut_obj_add_val(doc, root, "result", result);
    } else if (str_eq(method, S("workspace/diagnostic/refresh"))) {
        if (c->events.diagnostics_refresh) c->events.diagnostics_refresh(c->events.user, c);
        yyjson_mut_obj_add_null(doc, root, "result");
    } else if (str_eq(method, S("workspace/semanticTokens/refresh"))) {
        if (c->events.tokens_refresh) c->events.tokens_refresh(c->events.user, c);
        yyjson_mut_obj_add_null(doc, root, "result");
    } else if (str_eq(method, S("workspace/codeLens/refresh"))) {
        if (c->events.lenses_refresh) c->events.lenses_refresh(c->events.user, c);
        yyjson_mut_obj_add_null(doc, root, "result");
    } else if (str_eq(method, S("client/registerCapability")) ||
               str_eq(method, S("client/unregisterCapability")) ||
               str_eq(method, S("window/workDoneProgress/create"))) {
        // Agreed to, and then nothing is done with it.
        yyjson_mut_obj_add_null(doc, root, "result");
    } else {
        yyjson_mut_val *error = yyjson_mut_obj(doc);
        log_write(c->events.log, LOG_INFO, "%s asked for %.*s, which celix does not do", c->name,
                  (int)method.len, (const char *)method.ptr);
        yyjson_mut_obj_add_sint(doc, error, "code", -32601); // "method not found"
        yyjson_mut_obj_add_str(doc, error, "message", "celix does not do this");
        yyjson_mut_obj_add_val(doc, root, "error", error);
    }
    // If it cannot be sent, the server is gone, which is found out elsewhere.
    st = send_doc(c, doc);
    (void)st;
}

// A token of work that reports progress, a string or a number, as text.
// False if it is neither or does not fit.
static bool progress_token(yyjson_val *token, char *out, usize cap) {
    int n;
    if (yyjson_is_str(token)) {
        n = snprintf(out, cap, "%s", yyjson_get_str(token));
    } else if (yyjson_is_int(token)) {
        n = snprintf(out, cap, "%lld", (long long)yyjson_get_sint(token));
    } else {
        return false;
    }
    return n > 0 && (usize)n < cap;
}

// "$/progress": a piece of work the server has begun, got on with, or
// finished. The editor is told each time, to show it.
static void on_progress(LspClient *c, yyjson_val *params) {
    yyjson_val *value = yyjson_obj_get(params, "value");
    yyjson_val *percentage = yyjson_obj_get(value, "percentage");
    yyjson_val *message = yyjson_obj_get(value, "message");
    yyjson_val *title = yyjson_obj_get(value, "title");
    Str kind = json_str(value, "kind");
    char token[sizeof c->progress[0].token];
    LspProgress *p = NULL;
    isize i;

    if (!progress_token(yyjson_obj_get(params, "token"), token, sizeof token)) return;
    for (i = 0; i < LSP_PROGRESS_MAX; i++) {
        if (c->progress[i].active && strcmp(c->progress[i].token, token) == 0) p = &c->progress[i];
    }
    if (str_eq(kind, S("begin"))) {
        // With no room, the one that has been quiet longest makes way.
        for (i = 0; i < LSP_PROGRESS_MAX && !p; i++) {
            if (!c->progress[i].active) p = &c->progress[i];
        }
        if (!p) {
            p = &c->progress[0];
            for (i = 1; i < LSP_PROGRESS_MAX; i++) {
                if (c->progress[i].stamp < p->stamp) p = &c->progress[i];
            }
        }
        *p = (LspProgress){.active = true, .percentage = -1};
        snprintf(p->token, sizeof p->token, "%s", token);
        snprintf(p->title, sizeof p->title, "%s", yyjson_is_str(title) ? yyjson_get_str(title) : "");
    } else if (!p) {
        return;
    } else if (str_eq(kind, S("end"))) {
        c->progress_ended = *p;
        c->progress_ended.message[0] = 0;
        if (yyjson_is_str(message)) {
            snprintf(c->progress_ended.message, sizeof c->progress_ended.message, "%s",
                     yyjson_get_str(message));
        }
        *p = (LspProgress){0};
    }
    if (p->active) {
        if (yyjson_is_str(message)) {
            snprintf(p->message, sizeof p->message, "%s", yyjson_get_str(message));
        }
        if (yyjson_is_int(percentage)) p->percentage = (i32)yyjson_get_sint(percentage);
        p->stamp = ++c->progress_stamp;
    }
    if (c->events.progress) c->events.progress(c->events.user, c);
    c->progress_ended = (LspProgress){0};
}

static void on_notification(LspClient *c, yyjson_val *message, Str method) {
    yyjson_val *params = yyjson_obj_get(message, "params");
    if (str_eq(method, S("textDocument/publishDiagnostics"))) {
        on_diagnostics(c, params);
    } else if (str_eq(method, S("$/progress"))) {
        on_progress(c, params);
    } else if (str_eq(method, S("window/logMessage"))) {
        byte_ring_write(&c->log, json_str(params, "message"));
        byte_ring_write(&c->log, S("\n"));
    } else if (str_eq(method, S("window/showMessage")) && c->events.message) {
        yyjson_val *type = yyjson_obj_get(params, "type");
        // 1 is an error, 2 a warning; the rest is news.
        c->events.message(c->events.user, c, yyjson_get_sint(type) == 1,
                          json_str(params, "message"));
    } else if (!str_eq(method, S("window/showMessage"))) {
        log_write(c->events.log, LOG_DEBUG, "%s sent %.*s, which celix does not take", c->name,
                  (int)method.len, (const char *)method.ptr);
    }
}

// One whole message from the server.
static void on_message(LspClient *c, Str body) {
    yyjson_alc alc = lsp_json_alc(&c->incoming);
    yyjson_doc *doc;
    yyjson_val *root;
    Str method;
    char *copy;

    // Read in place, in a copy the reader may write in and has room to
    // run past the end of: the arena for what is read, reset for each
    // message.
    arena_reset(&c->incoming);
    copy = arena_push_zero(&c->incoming, (usize)body.len + YYJSON_PADDING_SIZE, 1);
    if (!copy) {
        log_write(c->events.log, LOG_ERROR, "a message of %lld bytes from %s was dropped: %s",
                  (long long)body.len, c->name, status_name(CX_ERR_OOM));
        return;
    }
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

// Keeps the last line the program wrote to its error stream, and all of it
// that the log has room for.
static void on_stderr(void *user, Str bytes) {
    LspClient *c = user;
    last_line_feed(&c->last_error, bytes);
    byte_ring_write(&c->log, bytes);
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
                        Str settings, u64 timeout_ms, const LspEvents *events, Err *err) {
    ProcessOptions options = {0};
    Str *args, program, base;
    isize i, n;
    u8 *log;
    char *settings_text;
    Status st;

    if (c->process) return ERR(err, CX_ERR_BUSY, "the language server is already running");
    if (command_count <= 0) return ERR(err, CX_ERR_INVALID_ARG, "no language server to start");
    lsp_client_destroy(c);
    if (events) c->events = *events;
    c->loop = loop;
    c->timeout_ms = timeout_ms;
    st = arena_init(&c->arena, MB(4));
    if (st == CX_OK) st = arena_init(&c->message, GB(1));
    if (st == CX_OK) st = arena_init(&c->incoming, GB(1));
    if (st == CX_OK) st = lsp_frame_init(&c->frame);
    if (st == CX_OK) st = lsp_uri_from_path(&c->arena, root, &c->root_uri);
    if (st != CX_OK) {
        st = ERR(err, st, "cannot get ready to start a language server: %s", status_name(st));
        goto fail;
    }
    log = arena_push(&c->arena, LSP_LOG_BYTES, 1);
    if (!log) {
        st = ERR(err, CX_ERR_OOM, "out of memory");
        goto fail;
    }
    byte_ring_init(&c->log, log, LSP_LOG_BYTES);
    if (settings.len > 0) {
        yyjson_alc alc = lsp_json_alc(&c->arena);
        yyjson_doc *doc = NULL;
        st = str_to_cstr(&c->arena, settings, &settings_text);
        if (st == CX_OK) doc = yyjson_read_opts(settings_text, (size_t)settings.len, 0, &alc, NULL);
        c->settings = doc ? yyjson_doc_get_root(doc) : NULL;
        if (!yyjson_is_obj(c->settings)) {
            c->settings = NULL;
            st = ERR(err, st != CX_OK ? st : CX_ERR_INVALID_ARG,
                     "the language server's settings cannot be read: not a JSON object");
            goto fail;
        }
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
            if (send_doc(c, out.doc) == CX_OK &&
                remember(c, (LspPending){.id = id, .kind = PENDING_SHUTDOWN}) == CX_OK) {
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

Status lsp_did_save(LspClient *c, Str uri, Rope text) {
    Outgoing out;
    if (c->state != LSP_READY) return CX_ERR_BUSY;
    if (c->sync_none || !c->save) return CX_OK;
    TRY(begin(c, "textDocument/didSave", 0, &out));
    add_document(&out, out.params, "textDocument", uri);
    if (c->save_text) TRY(add_text(c, &out, out.params, "text", text));
    return send_doc(c, out.doc);
}

Status lsp_did_close(LspClient *c, Str uri) {
    return document_notice(c, "textDocument/didClose", uri);
}

// --- Questions -----------------------------------------------------------------

Status lsp_locations(LspClient *c, LspLocationKind kind, Str uri, LspPosition position,
                     LspLocationsFn fn, void *user) {
    Outgoing out;
    i64 id;
    ASSERT(kind >= 0 && kind < LSP_LOCATION_KIND_COUNT);
    if (c->state != LSP_READY || !free_pending(c)) return CX_ERR_BUSY;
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
    TRY(send_doc(c, out.doc));
    return remember(
        c, (LspPending){.id = id, .kind = PENDING_LOCATIONS, .locations = fn, .user = user});
}

Status lsp_format(LspClient *c, Str uri, const LspRange *range, i32 tab_size, bool insert_spaces,
                  u64 timeout_ms, LspEditsFn fn, void *user) {
    Outgoing out;
    yyjson_mut_val *options;
    i64 id;
    if (c->state != LSP_READY || !free_pending(c)) return CX_ERR_BUSY;
    if (range ? !c->can_format_range : !c->can_format) return CX_ERR_UNSUPPORTED;
    id = ++c->next_id;
    TRY(begin(c, range ? "textDocument/rangeFormatting" : "textDocument/formatting", id, &out));
    add_document(&out, out.params, "textDocument", uri);
    if (range) {
        yyjson_mut_val *stretch = yyjson_mut_obj(out.doc);
        yyjson_mut_obj_add_val(out.doc, stretch, "start", position_json(&out, range->start));
        yyjson_mut_obj_add_val(out.doc, stretch, "end", position_json(&out, range->end));
        yyjson_mut_obj_add_val(out.doc, out.params, "range", stretch);
    }
    options = yyjson_mut_obj(out.doc);
    yyjson_mut_obj_add_sint(out.doc, options, "tabSize", tab_size);
    yyjson_mut_obj_add_bool(out.doc, options, "insertSpaces", insert_spaces);
    yyjson_mut_obj_add_val(out.doc, out.params, "options", options);
    TRY(send_doc(c, out.doc));
    return remember(c, (LspPending){.id = id,
                                    .kind = PENDING_EDITS,
                                    .edits = fn,
                                    .user = user,
                                    .timeout_ms = timeout_ms});
}

Status lsp_document_highlight(LspClient *c, Str uri, LspPosition position, LspRangesFn fn,
                              void *user) {
    Outgoing out;
    i64 id;
    if (c->state != LSP_READY || !free_pending(c)) return CX_ERR_BUSY;
    if (!c->can_highlight) return CX_ERR_UNSUPPORTED;
    id = ++c->next_id;
    TRY(begin(c, "textDocument/documentHighlight", id, &out));
    add_document(&out, out.params, "textDocument", uri);
    yyjson_mut_obj_add_val(out.doc, out.params, "position", position_json(&out, position));
    TRY(send_doc(c, out.doc));
    return remember(
        c, (LspPending){.id = id, .kind = PENDING_HIGHLIGHT, .ranges = fn, .user = user});
}

Status lsp_inlay_hints(LspClient *c, Str uri, LspRange range, LspInlayHintsFn fn, void *user) {
    Outgoing out;
    i64 id;
    if (c->state != LSP_READY || !free_pending(c)) return CX_ERR_BUSY;
    if (!c->can_inlay_hint) return CX_ERR_UNSUPPORTED;
    id = ++c->next_id;
    TRY(begin(c, "textDocument/inlayHint", id, &out));
    add_document(&out, out.params, "textDocument", uri);
    yyjson_mut_obj_add_val(out.doc, out.params, "range", range_json(&out, range));
    TRY(send_doc(c, out.doc));
    return remember(
        c, (LspPending){.id = id, .kind = PENDING_INLAY_HINTS, .inlay_hints = fn, .user = user});
}

Status lsp_prepare_rename(LspClient *c, Str uri, LspPosition position, LspPrepareRenameFn fn,
                          void *user) {
    Outgoing out;
    i64 id;
    if (c->state != LSP_READY || !free_pending(c)) return CX_ERR_BUSY;
    if (!c->can_prepare_rename) return CX_ERR_UNSUPPORTED;
    id = ++c->next_id;
    TRY(begin(c, "textDocument/prepareRename", id, &out));
    add_document(&out, out.params, "textDocument", uri);
    yyjson_mut_obj_add_val(out.doc, out.params, "position", position_json(&out, position));
    TRY(send_doc(c, out.doc));
    return remember(c, (LspPending){.id = id,
                                    .kind = PENDING_PREPARE_RENAME,
                                    .prepare_rename = fn,
                                    .user = user});
}

Status lsp_rename(LspClient *c, Str uri, LspPosition position, Str name, LspWorkspaceEditFn fn,
                  void *user) {
    Outgoing out;
    i64 id;
    if (c->state != LSP_READY || !free_pending(c)) return CX_ERR_BUSY;
    if (!c->can_rename) return CX_ERR_UNSUPPORTED;
    id = ++c->next_id;
    TRY(begin(c, "textDocument/rename", id, &out));
    add_document(&out, out.params, "textDocument", uri);
    yyjson_mut_obj_add_val(out.doc, out.params, "position", position_json(&out, position));
    yyjson_mut_obj_add_strn(out.doc, out.params, "newName", (const char *)name.ptr,
                            (size_t)name.len);
    TRY(send_doc(c, out.doc));
    return remember(
        c, (LspPending){.id = id, .kind = PENDING_RENAME, .workspace_edit = fn, .user = user});
}

Status lsp_hover(LspClient *c, Str uri, LspPosition position, LspHoverFn fn, void *user) {
    Outgoing out;
    i64 id;
    if (c->state != LSP_READY || !free_pending(c)) return CX_ERR_BUSY;
    if (!c->can_hover) return CX_ERR_UNSUPPORTED;
    id = ++c->next_id;
    TRY(begin(c, "textDocument/hover", id, &out));
    add_document(&out, out.params, "textDocument", uri);
    yyjson_mut_obj_add_val(out.doc, out.params, "position", position_json(&out, position));
    TRY(send_doc(c, out.doc));
    return remember(c, (LspPending){.id = id, .kind = PENDING_HOVER, .user = user, .hover = fn});
}

Status lsp_completion(LspClient *c, Str uri, LspPosition position, Str trigger, LspCompletionFn fn,
                      void *user) {
    Outgoing out;
    yyjson_mut_val *context;
    i64 id;
    if (c->state != LSP_READY || !free_pending(c)) return CX_ERR_BUSY;
    if (!c->can_complete) return CX_ERR_UNSUPPORTED;
    id = ++c->next_id;
    TRY(begin(c, "textDocument/completion", id, &out));
    add_document(&out, out.params, "textDocument", uri);
    yyjson_mut_obj_add_val(out.doc, out.params, "position", position_json(&out, position));
    // Asked for (1), or by typing one of the server's characters (2).
    context = yyjson_mut_obj(out.doc);
    yyjson_mut_obj_add_sint(out.doc, context, "triggerKind", trigger.len > 0 ? 2 : 1);
    if (trigger.len > 0) {
        yyjson_mut_obj_add_strncpy(out.doc, context, "triggerCharacter",
                                   (const char *)trigger.ptr, (size_t)trigger.len);
    }
    yyjson_mut_obj_add_val(out.doc, out.params, "context", context);
    TRY(send_doc(c, out.doc));
    return remember(
        c, (LspPending){.id = id, .kind = PENDING_COMPLETION, .user = user, .completion = fn});
}

Status lsp_completion_resolve(LspClient *c, Str data, LspCompletionFn fn, void *user) {
    Outgoing out;
    i64 id;
    if (c->state != LSP_READY || !free_pending(c)) return CX_ERR_BUSY;
    if (!c->can_resolve) return CX_ERR_UNSUPPORTED;
    id = ++c->next_id;
    // The item, as it was sent, is the question.
    TRY(begin_with_params(c, "completionItem/resolve", id, data, &out));
    TRY(send_doc(c, out.doc));
    return remember(
        c, (LspPending){.id = id, .kind = PENDING_RESOLVE, .user = user, .completion = fn});
}

Status lsp_document_symbols(LspClient *c, Str uri, LspSymbolsFn fn, void *user) {
    Outgoing out;
    i64 id;
    if (c->state != LSP_READY || !free_pending(c)) return CX_ERR_BUSY;
    if (!c->can_document_symbols) return CX_ERR_UNSUPPORTED;
    id = ++c->next_id;
    TRY(begin(c, "textDocument/documentSymbol", id, &out));
    add_document(&out, out.params, "textDocument", uri);
    TRY(send_doc(c, out.doc));
    return remember(c,
                    (LspPending){.id = id, .kind = PENDING_SYMBOLS, .symbols = fn, .user = user});
}

Status lsp_workspace_symbols(LspClient *c, Str query, LspSymbolsFn fn, void *user) {
    Outgoing out;
    i64 id;
    if (c->state != LSP_READY || !free_pending(c)) return CX_ERR_BUSY;
    if (!c->can_workspace_symbols) return CX_ERR_UNSUPPORTED;
    id = ++c->next_id;
    TRY(begin(c, "workspace/symbol", id, &out));
    yyjson_mut_obj_add_strn(out.doc, out.params, "query", (const char *)query.ptr,
                            (size_t)query.len);
    TRY(send_doc(c, out.doc));
    return remember(c,
                    (LspPending){.id = id, .kind = PENDING_SYMBOLS, .symbols = fn, .user = user});
}

Status lsp_workspace_diagnostics(LspClient *c, LspWorkspaceDiagnosticsFn fn, void *user) {
    Outgoing out;
    i64 id;
    if (c->state != LSP_READY || !free_pending(c)) return CX_ERR_BUSY;
    if (!c->can_workspace_diagnostics) return CX_ERR_UNSUPPORTED;
    id = ++c->next_id;
    TRY(begin(c, "workspace/diagnostic", id, &out));
    yyjson_mut_obj_add_val(out.doc, out.params, "previousResultIds", yyjson_mut_arr(out.doc));
    TRY(send_doc(c, out.doc));
    return remember(c, (LspPending){.id = id,
                                    .kind = PENDING_WORKSPACE_DIAGNOSTICS,
                                    .workspace_diagnostics = fn,
                                    .user = user});
}

Status lsp_diagnostic(LspClient *c, Str uri, Str previous, LspDiagnosticReportFn fn, void *user) {
    Outgoing out;
    i64 id;
    if (c->state != LSP_READY || !free_pending(c)) return CX_ERR_BUSY;
    if (!c->can_pull_diagnostics) return CX_ERR_UNSUPPORTED;
    id = ++c->next_id;
    TRY(begin(c, "textDocument/diagnostic", id, &out));
    add_document(&out, out.params, "textDocument", uri);
    if (previous.len > 0) {
        yyjson_mut_obj_add_strn(out.doc, out.params, "previousResultId", (const char *)previous.ptr,
                                (size_t)previous.len);
    }
    TRY(send_doc(c, out.doc));
    return remember(c, (LspPending){.id = id,
                                    .kind = PENDING_DIAGNOSTIC,
                                    .diagnostic_report = fn,
                                    .user = user});
}

Status lsp_semantic_tokens(LspClient *c, Str uri, Str previous, LspTokensFn fn, void *user) {
    bool delta = previous.len > 0 && c->can_tokens_delta;
    Outgoing out;
    i64 id;
    if (c->state != LSP_READY || !free_pending(c)) return CX_ERR_BUSY;
    if (!c->can_tokens) return CX_ERR_UNSUPPORTED;
    id = ++c->next_id;
    TRY(begin(c,
              delta ? "textDocument/semanticTokens/full/delta" : "textDocument/semanticTokens/full",
              id, &out));
    add_document(&out, out.params, "textDocument", uri);
    if (delta) {
        yyjson_mut_obj_add_strn(out.doc, out.params, "previousResultId", (const char *)previous.ptr,
                                (size_t)previous.len);
    }
    TRY(send_doc(c, out.doc));
    return remember(c, (LspPending){.id = id, .kind = PENDING_TOKENS, .tokens = fn, .user = user});
}

Status lsp_prepare_calls(LspClient *c, Str uri, LspPosition position, LspCallsFn fn, void *user) {
    Outgoing out;
    i64 id;
    if (c->state != LSP_READY || !free_pending(c)) return CX_ERR_BUSY;
    if (!c->can_call_hierarchy) return CX_ERR_UNSUPPORTED;
    id = ++c->next_id;
    TRY(begin(c, "textDocument/prepareCallHierarchy", id, &out));
    add_document(&out, out.params, "textDocument", uri);
    yyjson_mut_obj_add_val(out.doc, out.params, "position", position_json(&out, position));
    TRY(send_doc(c, out.doc));
    return remember(
        c, (LspPending){.id = id, .kind = PENDING_PREPARE_CALLS, .calls = fn, .user = user});
}

Status lsp_calls(LspClient *c, Str item, bool incoming, LspCallsFn fn, void *user) {
    yyjson_alc alc = lsp_json_alc(&c->message);
    yyjson_doc *doc;
    Outgoing out;
    char *copy;
    i64 id;
    if (c->state != LSP_READY || !free_pending(c)) return CX_ERR_BUSY;
    if (!c->can_call_hierarchy) return CX_ERR_UNSUPPORTED;
    id = ++c->next_id;
    TRY(begin(c, incoming ? "callHierarchy/incomingCalls" : "callHierarchy/outgoingCalls", id,
              &out));
    TRY(str_to_cstr(&c->message, item, &copy));
    doc = yyjson_read_opts(copy, (size_t)item.len, 0, &alc, NULL);
    if (!doc) return CX_ERR_INVALID_ARG;
    if (!yyjson_mut_obj_add_val(out.doc, out.params, "item",
                                yyjson_val_mut_copy(out.doc, yyjson_doc_get_root(doc)))) {
        return CX_ERR_OOM;
    }
    TRY(send_doc(c, out.doc));
    return remember(c, (LspPending){.id = id,
                                    .kind = incoming ? PENDING_INCOMING_CALLS
                                                     : PENDING_OUTGOING_CALLS,
                                    .calls = fn,
                                    .user = user});
}

Status lsp_code_lenses(LspClient *c, Str uri, LspCodeLensFn fn, void *user) {
    Outgoing out;
    i64 id;
    if (c->state != LSP_READY || !free_pending(c)) return CX_ERR_BUSY;
    if (!c->can_code_lens) return CX_ERR_UNSUPPORTED;
    id = ++c->next_id;
    TRY(begin(c, "textDocument/codeLens", id, &out));
    add_document(&out, out.params, "textDocument", uri);
    TRY(send_doc(c, out.doc));
    return remember(
        c, (LspPending){.id = id, .kind = PENDING_CODE_LENS, .code_lenses = fn, .user = user});
}

Status lsp_code_lens_resolve(LspClient *c, Str lens, LspCodeLensFn fn, void *user) {
    Outgoing out;
    i64 id;
    if (c->state != LSP_READY || !free_pending(c)) return CX_ERR_BUSY;
    if (!c->can_resolve_code_lens) return CX_ERR_UNSUPPORTED;
    id = ++c->next_id;
    TRY(begin_with_params(c, "codeLens/resolve", id, lens, &out));
    TRY(send_doc(c, out.doc));
    return remember(c, (LspPending){.id = id,
                                    .kind = PENDING_CODE_LENS_RESOLVE,
                                    .code_lenses = fn,
                                    .user = user});
}

void lsp_cancel(LspClient *c, const void *user) {
    isize i;
    ASSERT(user != NULL);
    for (i = 0; i < LSP_PENDING_MAX; i++) {
        LspPending p = c->pending[i];
        if (p.id == 0 || p.user != user) continue;
        c->pending[i] = (LspPending){0};
        send_cancel(c, p.id);
    }
    if (c->timer && lsp_client_pending(c) == 0) {
        loop_timer_cancel(c->timer);
        c->timer = NULL;
    }
}

Status lsp_signature_help(LspClient *c, Str uri, LspPosition position, u64 timeout_ms,
                          LspSignatureFn fn, void *user) {
    Outgoing out;
    i64 id;
    if (c->state != LSP_READY || !free_pending(c)) return CX_ERR_BUSY;
    if (!c->can_signature) return CX_ERR_UNSUPPORTED;
    id = ++c->next_id;
    TRY(begin(c, "textDocument/signatureHelp", id, &out));
    add_document(&out, out.params, "textDocument", uri);
    yyjson_mut_obj_add_val(out.doc, out.params, "position", position_json(&out, position));
    TRY(send_doc(c, out.doc));
    return remember(c, (LspPending){.id = id,
                                    .kind = PENDING_SIGNATURE,
                                    .signature = fn,
                                    .user = user,
                                    .timeout_ms = timeout_ms});
}

// --- Code actions ------------------------------------------------------------------

Status lsp_code_actions(LspClient *c, Str uri, LspRange range, const LspDiagnostic *diagnostics,
                        isize count, LspCodeActionsFn fn, void *user) {
    Outgoing out;
    yyjson_mut_val *context, *list;
    isize i;
    i64 id;
    if (c->state != LSP_READY || !free_pending(c)) return CX_ERR_BUSY;
    if (!c->can_code_action) return CX_ERR_UNSUPPORTED;
    id = ++c->next_id;
    TRY(begin(c, "textDocument/codeAction", id, &out));
    add_document(&out, out.params, "textDocument", uri);
    yyjson_mut_obj_add_val(out.doc, out.params, "range", range_json(&out, range));
    // The diagnostics as the server sent them, but for where they are now:
    // their code as it was, a number or a string, and their data verbatim.
    list = yyjson_mut_arr(out.doc);
    for (i = 0; i < count; i++) {
        const LspDiagnostic *d = &diagnostics[i];
        yyjson_mut_val *item = yyjson_mut_obj(out.doc);
        yyjson_mut_obj_add_val(out.doc, item, "range", range_json(&out, d->range));
        yyjson_mut_obj_add_sint(out.doc, item, "severity", (i64)d->severity);
        if (d->code.len > 0) {
            yyjson_mut_obj_add_val(out.doc, item, "code",
                                   d->code_number
                                       ? yyjson_mut_rawncpy(out.doc, (const char *)d->code.ptr,
                                                            (size_t)d->code.len)
                                       : yyjson_mut_strncpy(out.doc, (const char *)d->code.ptr,
                                                            (size_t)d->code.len));
        }
        if (d->source.len > 0) {
            yyjson_mut_obj_add_strncpy(out.doc, item, "source", (const char *)d->source.ptr,
                                       (size_t)d->source.len);
        }
        yyjson_mut_obj_add_strncpy(out.doc, item, "message", (const char *)d->message.ptr,
                                   (size_t)d->message.len);
        if (d->unnecessary || d->deprecated) {
            yyjson_mut_val *tags = yyjson_mut_arr(out.doc);
            if (d->unnecessary) yyjson_mut_arr_add_sint(out.doc, tags, 1);
            if (d->deprecated) yyjson_mut_arr_add_sint(out.doc, tags, 2);
            yyjson_mut_obj_add_val(out.doc, item, "tags", tags);
        }
        if (d->data.len > 0) {
            yyjson_mut_obj_add_val(
                out.doc, item, "data",
                yyjson_mut_rawncpy(out.doc, (const char *)d->data.ptr, (size_t)d->data.len));
        }
        if (!yyjson_mut_arr_add_val(list, item)) return CX_ERR_OOM;
    }
    // Asked for by the person (1), not by the editor on its own.
    context = yyjson_mut_obj(out.doc);
    yyjson_mut_obj_add_val(out.doc, context, "diagnostics", list);
    yyjson_mut_obj_add_sint(out.doc, context, "triggerKind", 1);
    yyjson_mut_obj_add_val(out.doc, out.params, "context", context);
    TRY(send_doc(c, out.doc));
    return remember(
        c, (LspPending){.id = id, .kind = PENDING_CODE_ACTIONS, .code_actions = fn, .user = user});
}

Status lsp_code_action_resolve(LspClient *c, Str action, LspCodeActionsFn fn, void *user) {
    Outgoing out;
    i64 id;
    if (c->state != LSP_READY || !free_pending(c)) return CX_ERR_BUSY;
    if (!c->can_resolve_code_action) return CX_ERR_UNSUPPORTED;
    id = ++c->next_id;
    TRY(begin_with_params(c, "codeAction/resolve", id, action, &out));
    TRY(send_doc(c, out.doc));
    return remember(c, (LspPending){.id = id,
                                    .kind = PENDING_CODE_ACTION_RESOLVE,
                                    .code_actions = fn,
                                    .user = user});
}

Status lsp_code_action_edit(Arena *a, Str action, LspWorkspaceEdit *out, Str *error) {
    yyjson_alc alc = lsp_json_alc(a);
    yyjson_doc *doc;
    char *copy;
    *out = (LspWorkspaceEdit){0};
    TRY(str_to_cstr(a, action, &copy));
    doc = yyjson_read_opts(copy, (size_t)action.len, 0, &alc, NULL);
    if (!doc) {
        *error = S("the action cannot be read");
        return CX_ERR_INVALID_ARG;
    }
    return workspace_edit_from_json(a, yyjson_obj_get(yyjson_doc_get_root(doc), "edit"), out,
                                    error);
}

Status lsp_execute_command(LspClient *c, Str action, LspDoneFn fn, void *user) {
    yyjson_alc alc = lsp_json_alc(&c->message);
    yyjson_val *command, *arguments;
    yyjson_doc *doc;
    Outgoing out;
    char *copy;
    i64 id;
    if (c->state != LSP_READY || !free_pending(c)) return CX_ERR_BUSY;
    id = ++c->next_id;
    TRY(begin(c, "workspace/executeCommand", id, &out));
    TRY(str_to_cstr(&c->message, action, &copy));
    doc = yyjson_read_opts(copy, (size_t)action.len, 0, &alc, NULL);
    // A bare Command names its command itself; a CodeAction holds a Command.
    command = yyjson_doc_get_root(doc);
    if (!yyjson_is_str(yyjson_obj_get(command, "command"))) {
        command = yyjson_obj_get(command, "command");
    }
    if (!yyjson_is_str(yyjson_obj_get(command, "command"))) return CX_ERR_INVALID_ARG;
    arguments = yyjson_obj_get(command, "arguments");
    if (!yyjson_mut_obj_add_val(out.doc, out.params, "command",
                                yyjson_val_mut_copy(out.doc, yyjson_obj_get(command, "command")))) {
        return CX_ERR_OOM;
    }
    if (arguments && !yyjson_mut_obj_add_val(out.doc, out.params, "arguments",
                                             yyjson_val_mut_copy(out.doc, arguments))) {
        return CX_ERR_OOM;
    }
    TRY(send_doc(c, out.doc));
    return remember(c, (LspPending){.id = id, .kind = PENDING_EXECUTE, .done = fn, .user = user});
}

Status lsp_workspace_command(LspClient *c, Str name, Str arguments, LspDoneFn fn, void *user) {
    yyjson_alc alc = lsp_json_alc(&c->message);
    yyjson_doc *doc = NULL;
    Outgoing out;
    char *copy;
    isize at;
    bool listed = false;
    i64 id;
    for (at = 0; at < c->commands_len && !listed; at += (isize)strlen(c->commands + at) + 1) {
        listed = str_eq(str_from_cstr(c->commands + at), name);
    }
    if (!listed) return CX_ERR_UNSUPPORTED;
    if (c->state != LSP_READY || !free_pending(c)) return CX_ERR_BUSY;
    id = ++c->next_id;
    TRY(begin(c, "workspace/executeCommand", id, &out));
    if (arguments.len > 0) {
        TRY(str_to_cstr(&c->message, arguments, &copy));
        doc = yyjson_read_opts(copy, (size_t)arguments.len, 0, &alc, NULL);
        if (!doc || !yyjson_is_arr(yyjson_doc_get_root(doc))) return CX_ERR_INVALID_ARG;
    }
    if (!yyjson_mut_obj_add_strncpy(out.doc, out.params, "command", (const char *)name.ptr,
                                    (size_t)name.len) ||
        (doc && !yyjson_mut_obj_add_val(out.doc, out.params, "arguments",
                                        yyjson_val_mut_copy(out.doc, yyjson_doc_get_root(doc))))) {
        return CX_ERR_OOM;
    }
    TRY(send_doc(c, out.doc));
    return remember(c, (LspPending){.id = id, .kind = PENDING_EXECUTE, .done = fn, .user = user});
}

Status lsp_client_request(LspClient *c, Str method, Str params_json, u64 timeout_ms, LspRawFn cb,
                          void *user) {
    yyjson_mut_doc *doc;
    yyjson_mut_val *root;
    i64 id;
    ASSERT(cb != NULL);
    if (method.len <= 0) return CX_ERR_INVALID_ARG;
    if (c->state != LSP_READY || !free_pending(c)) return CX_ERR_BUSY;
    id = ++c->next_id;
    TRY(start_message(c, &doc, &root));
    if (!yyjson_mut_obj_add_sint(doc, root, "id", id) ||
        !yyjson_mut_obj_add_strncpy(doc, root, "method", (const char *)method.ptr,
                                    (size_t)method.len)) {
        return CX_ERR_OOM;
    }
    if (params_json.len > 0) {
        yyjson_alc alc = lsp_json_alc(&c->message);
        yyjson_doc *parsed;
        yyjson_mut_val *copied;
        char *copy;
        TRY(str_to_cstr(&c->message, params_json, &copy));
        parsed = yyjson_read_opts(copy, (size_t)params_json.len, 0, &alc, NULL);
        if (!parsed) return CX_ERR_INVALID_ARG;
        copied = yyjson_val_mut_copy(doc, yyjson_doc_get_root(parsed));
        if (!copied || !yyjson_mut_obj_add_val(doc, root, "params", copied)) return CX_ERR_OOM;
    }
    TRY(send_doc(c, doc));
    return remember(c, (LspPending){.id = id,
                                    .kind = PENDING_RAW,
                                    .raw = cb,
                                    .user = user,
                                    .timeout_ms = timeout_ms});
}
