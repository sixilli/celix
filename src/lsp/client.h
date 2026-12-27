// Client: one running language server, and the conversation with it.
//
// A language server is a separate program that knows a project: where
// things are defined, what is wrong with the code. The editor starts it,
// tells it which documents are open and how they change, and asks it
// questions. This module is that conversation, in the editor's own terms:
// what goes over the wire (JSON-RPC, the Language Server Protocol) is
// built and read here and seen nowhere else.
//
// Everything happens on the main thread, in the event loop's callbacks.
// Nothing here waits: a question is sent, and its answer comes later to
// the function given with it. Each client has a time limit, and one timer
// that keeps it: a question not answered within the limit is given up on
// (its asker is told CX_ERR_TIMEOUT, and the server is told it need not
// answer), a server that does not answer the greeting in time has failed,
// and one that does not end in time when asked to is ended.
//
// The life of a client:
//
//   lsp_client_start      the program is started and greeted
//   ... LSP_STARTING ...  nothing may be sent yet
//   events.state_changed  LSP_READY: documents may be opened, questions asked
//   ...
//   lsp_client_stop       it is asked to end; LSP_STOPPED when it has
//   lsp_client_destroy    whatever state it is in
//
// If the program cannot be started, dies, sends what cannot be read, or
// does not answer the greeting in time, the state becomes LSP_FAILED, with
// the reason in `failure`.
#ifndef CELIX_LSP_CLIENT_H
#define CELIX_LSP_CLIENT_H

#include "base/base.h"
#include "core/byte_ring.h"
#include "core/last_line.h"
#include "core/rope.h"
#include "lsp/edit.h"
#include "lsp/frame.h"
#include "lsp/position.h"
#include "lsp/tokens.h"
#include "mem/arena.h"
#include "platform/loop.h"
#include "platform/process.h"

typedef struct LspClient LspClient;
typedef struct Log Log;

typedef enum LspState {
    LSP_STOPPED,  // not running
    LSP_STARTING, // started, and being greeted
    LSP_READY,
    LSP_STOPPING, // asked to end
    LSP_FAILED
} LspState;

typedef enum LspSeverity {
    LSP_ERROR = 1,
    LSP_WARNING = 2,
    LSP_INFORMATION = 3,
    LSP_HINT = 4
} LspSeverity;

// A place in a file.
typedef struct LspLocation {
    Str uri;
    LspRange range;
} LspLocation;

// The most places a diagnostic's related information keeps: a server's list
// past this many is cut.
#define LSP_RELATED_MAX 8

// Another place a diagnostic is about, and what is there to see.
typedef struct LspRelated {
    LspLocation location;
    Str message;
} LspRelated;

// Something a server has to say about a stretch of a document.
typedef struct LspDiagnostic {
    LspRange range;
    LspSeverity severity;
    Str message;
    Str source; // who says so ("clang"), often empty
    Str code;   // the server's name for the kind of problem ("E0308"); a number is its digits; often empty
    bool code_number; // `code` was sent as a number
    bool unnecessary; // tagged as unused or unreachable code
    bool deprecated;  // tagged as use of something deprecated
    // What the server sent with it to have back unchanged when it is asked
    // about the diagnostic (code actions), as JSON; empty if nothing.
    Str data;
    // Its related information, as read: none if it had none or what it had
    // could not be read.
    const LspRelated *related;
    isize related_count;
} LspDiagnostic;

// A report that says nothing of the version of the document it is about.
#define LSP_VERSION_UNKNOWN (-1)

// What a server says is wrong with one document, in its answer about the
// whole project.
typedef struct LspDocumentDiagnostics {
    Str uri;
    const LspDiagnostic *items;
    isize count;
} LspDocumentDiagnostics;

// Edits a server asks for to one document, in the text of `version` of it
// (LSP_VERSION_UNKNOWN if it does not say, as for a file that is not open).
typedef struct LspDocumentEdit {
    Str uri;
    i64 version;
    const LspEdit *edits;
    isize count;
} LspDocumentEdit;

// Edits a server asks for across the workspace (a WorkspaceEdit): to each
// document named, in order. One document may be named more than once.
typedef struct LspWorkspaceEdit {
    const LspDocumentEdit *documents;
    isize count;
} LspWorkspaceEdit;

// What a client tells its owner unasked. Any may be NULL. What they are
// given (strings, arrays) is good only until they return.
typedef struct LspEvents {
    void *user;
    // The state changed: look at `c->state`.
    void (*state_changed)(void *user, LspClient *c);
    // The server's whole list of what is wrong with a document; it
    // replaces any earlier list for that document. An empty list means
    // nothing is. `version` is that of the document it was made for, as sent
    // in didOpen and didChange, or LSP_VERSION_UNKNOWN.
    void (*diagnostics)(void *user, LspClient *c, Str uri, i64 version, const LspDiagnostic *items,
                        isize count);
    // Something the server wants the user to read.
    void (*message)(void *user, LspClient *c, bool is_error, Str text);
    // A piece of work the server reports on has begun, moved on or ended:
    // see lsp_client_progress.
    void (*progress)(void *user, LspClient *c);
    // The server asks for edits to be made (workspace/applyEdit). `st` is
    // CX_OK with the edit, or why it cannot be had: CX_ERR_INVALID_ARG if it
    // could not be read, CX_ERR_UNSUPPORTED if it would create, rename or
    // delete a file, with what in `error`. Returns CX_OK if every edit was
    // made; otherwise `err` says why, for the server. If NULL, every such
    // request is refused.
    Status (*apply_edit)(void *user, LspClient *c, Status st, const LspWorkspaceEdit *edit,
                         Str error, Err *err);
    // Where the client writes what it passes over without telling anyone:
    // what the server sent that celix does not take, and messages dropped.
    Log *log;
    // The server says that what it said is wrong may have changed for
    // reasons other than changes to the documents
    // (workspace/diagnostic/refresh): every document is to be asked about
    // again. The request is answered whether or not this is set.
    void (*diagnostics_refresh)(void *user, LspClient *c);
    // The server says what it said each name of a document is may have
    // changed for reasons other than changes to the documents
    // (workspace/semanticTokens/refresh): every document is to be asked
    // about again. The request is answered whether or not this is set.
    void (*tokens_refresh)(void *user, LspClient *c);
    // The same of its code lenses (workspace/codeLens/refresh).
    void (*lenses_refresh)(void *user, LspClient *c);
} LspEvents;

// The questions whose answer is a list of places.
typedef enum LspLocationKind {
    LSP_LOCATION_DEFINITION,
    LSP_LOCATION_DECLARATION,
    LSP_LOCATION_TYPE_DEFINITION,
    LSP_LOCATION_IMPLEMENTATION,
    LSP_LOCATION_REFERENCES, // every use, the declaration among them
    LSP_LOCATION_KIND_COUNT
} LspLocationKind;

// The answer to a question about places (where something is defined).
// `st` is CX_OK with the places, of which there may be none;
// CX_ERR_CANCELLED if the client ended before the server answered;
// CX_ERR_TIMEOUT if the server did not answer in time; or another error,
// with the server's own words in `error`.
typedef void (*LspLocationsFn)(void *user, Status st, const LspLocation *items, isize count,
                               Str error);

// The answer to a question whose answer is edits to the document asked
// about (lsp/edit.h), in the text the server knew when it was asked. `st`
// as for LspLocationsFn; CX_ERR_INVALID_ARG if an edit could not be read,
// when none of them is given.
typedef void (*LspEditsFn)(void *user, Status st, const LspEdit *items, isize count, Str error);
// The answer to a question about the thing at a place (hover). `st` is as
// for LspLocationsFn; with CX_OK, `text` is what the server says of it,
// empty if nothing, and `markdown` says whether it is written in Markdown
// rather than plain text.
typedef void (*LspHoverFn)(void *user, Status st, Str text, bool markdown, Str error);
// The answer to a question whose answer is edits across the workspace
// (rename). `st` as for LspLocationsFn; with CX_OK, `edit` holds the edits,
// of which there may be none. CX_ERR_INVALID_ARG if an edit could not be
// read, and CX_ERR_UNSUPPORTED if one would create, rename or delete a file,
// with what in `error`: then none of them is given.
typedef void (*LspWorkspaceEditFn)(void *user, Status st, const LspWorkspaceEdit *edit, Str error);
// The answer to whether the thing at a place can be renamed. `st` as for
// LspLocationsFn, and CX_ERR_NOT_FOUND if there is nothing there to rename.
// With CX_OK, `range` is the stretch of text that would be renamed and
// `placeholder` the name to offer for it, either of which may be missing
// (NULL, empty): then the word at the place is meant.
typedef void (*LspPrepareRenameFn)(void *user, Status st, const LspRange *range, Str placeholder,
                                   Str error);

// The protocol's SymbolKinds run from 1 to 26.
#define LSP_SYMBOL_KIND_FIRST 1
#define LSP_SYMBOL_KIND_LAST 26

// A named thing in code (a function, a type) and where its name is.
// Document symbols that nest are given flat, each with the name of what
// holds it.
typedef struct LspSymbol {
    Str name;
    Str container; // what holds it; empty at the top level or if the server does not say
    i32 kind;      // the protocol's SymbolKind, 1 to 26 (lsp_symbol_kind_name)
    Str uri;       // its document; empty if the server leaves that to the question
    LspRange range;
} LspSymbol;

// The answer to a question about symbols. `st` is as for LspLocationsFn,
// with the symbols, of which there may be none, when it is CX_OK.
typedef void (*LspSymbolsFn)(void *user, Status st, const LspSymbol *items, isize count,
                             Str error);

// What a server says of the call at a place: the signature it thinks is
// meant (`index` of `count`), as text, and the stretch of it that is the
// parameter being written, as bytes of `label` ([active_from, active_to);
// empty if the server marks none).
typedef struct LspSignature {
    Str label;
    isize active_from;
    isize active_to;
    isize index;
    isize count;
} LspSignature;

// The answer to a question about the call at a place. `st` is as for
// LspLocationsFn; with CX_OK, `signature` is NULL if the server knows of no
// call there.
typedef void (*LspSignatureFn)(void *user, Status st, const LspSignature *signature, Str error);

// The answer to a question whose answer is stretches of the document asked
// about (where the thing at a place is named). `st` is as for
// LspLocationsFn, with the ranges, of which there may be none, when it is
// CX_OK.
typedef void (*LspRangesFn)(void *user, Status st, const LspRange *items, isize count, Str error);

// The protocol's InlayHintKinds; 0 where a hint has none.
#define LSP_INLAY_HINT_TYPE 1
#define LSP_INLAY_HINT_PARAMETER 2

// Text a server would have drawn among a document's text, at `position`.
typedef struct LspInlayHint {
    LspPosition position;
    Str label; // its label's parts joined, if it is given in parts
    i32 kind;  // LSP_INLAY_HINT_*, or 0
    bool padding_left;
    bool padding_right;
} LspInlayHint;

// The answer to a question about inlay hints. `st` is as for
// LspLocationsFn, with the hints, of which there may be none, in the order
// the server gives them, when it is CX_OK. A hint that cannot be read is
// left out.
typedef void (*LspInlayHintsFn)(void *user, Status st, const LspInlayHint *items, isize count,
                                Str error);

// One thing a server offers to complete the word at a place with.
typedef struct LspCompletionItem {
    Str label;  // what is shown
    Str filter; // what is matched against what has been typed: its filterText, or the label
    Str sort;   // what orders it among the others: its sortText, or the label
    Str text;   // what goes in: its edit's text, its insertText, or the label
    bool snippet; // `text` is a snippet, with tab stops in it ("$1", "${1:name}")
    // Whether the server says what `text` replaces, and if so the range, in
    // the text as it was when asked (of an InsertReplaceEdit, the range for
    // inserting). Otherwise it replaces the word typed so far.
    bool has_range;
    LspRange range;
    const LspEdit *extra; // edits elsewhere that go with it (an import, say)
    isize extra_count;
    Str detail;        // a line about it (a type, a signature); often empty
    Str documentation; // often empty
    bool markdown;     // the documentation is written in Markdown
    // The item as the server sent it, in JSON, for lsp_completion_resolve;
    // empty if the server cannot resolve items.
    Str data;
} LspCompletionItem;

// The answer to a question about completions: `st` is as for
// LspLocationsFn, and CX_ERR_INVALID_ARG if an item could not be read; with
// CX_OK, the items, of which there may be none, and whether the list is
// `incomplete`: typing more should ask again rather than narrow it.
typedef void (*LspCompletionFn)(void *user, Status st, const LspCompletionItem *items, isize count,
                                bool incomplete, Str error);

// A copy of `item` whose text and edits are all in `a`, to keep past the
// answer it came in.
MUST_CHECK Status lsp_completion_item_copy(Arena *a, const LspCompletionItem *item,
                                           LspCompletionItem *out);

// One thing a server offers to do with a stretch of a document: a CodeAction,
// or a bare Command.
typedef struct LspCodeAction {
    Str title;
    bool disabled;    // the server says it cannot be done now
    bool has_edit;    // it carries edits to make (lsp_code_action_edit)
    bool has_command; // it carries a command for the server to run (lsp_execute_command)
    // The action as the server sent it, in JSON, for the functions that take it.
    Str json;
} LspCodeAction;

// The answer to a question about code actions: `st` is as for
// LspLocationsFn; with CX_OK, the actions, of which there may be none (those
// without a title are left out).
typedef void (*LspCodeActionsFn)(void *user, Status st, const LspCodeAction *items, isize count,
                                 Str error);
// The answer to a request that has no answer but whether it was done: `st`
// as for LspLocationsFn.
typedef void (*LspDoneFn)(void *user, Status st, Str error);
// The answer to a question about what is wrong across the project: `st` as
// for LspLocationsFn; with CX_OK, a report for each document the server
// gives one for, of which there may be none. A report that says only that
// nothing has changed since an earlier answer is left out.
typedef void (*LspWorkspaceDiagnosticsFn)(void *user, Status st,
                                          const LspDocumentDiagnostics *documents, isize count,
                                          Str error);
// The answer to a question about what is wrong with one document. `st` is as
// for LspLocationsFn, and CX_ERR_RETRY if the server could not answer now and
// asked for the question to be asked again. With CX_OK: `unchanged`, the
// server says nothing has changed since the result `previous` it was given
// (`items` are then none); otherwise the whole list `items`, which may be
// empty. `result_id` is what to give as `previous` next time, empty if the
// server offers none. `related` are whole reports on other documents the
// answer carries (those it says are unchanged are left out).
typedef void (*LspDiagnosticReportFn)(void *user, Status st, bool unchanged, Str result_id,
                                      const LspDiagnostic *items, isize count,
                                      const LspDocumentDiagnostics *related, isize related_count,
                                      Str error);

// A server's answer about what each name of a document is (semantic tokens):
// with `delta`, changes (`edits`) to the numbers of its answer named in the
// question; otherwise all the numbers, `data`. `result_id` is what to name
// this answer by when asking next time, empty if the server offers none.
typedef struct LspTokensAnswer {
    Str result_id;
    bool delta;
    const u32 *data;
    isize count;
    const LspTokenEdit *edits;
    isize edit_count;
} LspTokensAnswer;

// The answer to a question about semantic tokens. `st` is as for
// LspLocationsFn, and CX_ERR_INVALID_ARG if the answer cannot be read (a
// number that is not one of 32 bits, no numbers and no changes); with CX_OK,
// `answer` is the answer.
typedef void (*LspTokensFn)(void *user, Status st, const LspTokensAnswer *answer, Str error);

// A command a server attaches to a stretch of a document (a CodeLens): "3
// references", "Run test". A server may leave out the command, to be asked
// for when the lens is to be shown (lsp_code_lens_resolve).
typedef struct LspCodeLens {
    LspRange range;
    Str title;        // its command's title; empty if it has no command
    bool has_command; // it carries a command to run (lsp_execute_command)
    Str json;         // the lens as the server sent it, for the functions that take it
} LspCodeLens;

// The answer to a question about code lenses. `st` is as for LspLocationsFn;
// with CX_OK, the lenses, of which there may be none, in the order given (one
// with no range that can be read, or with a command without a title, is left
// out). To codeLens/resolve, the one lens, and CX_ERR_INVALID_ARG if it cannot
// be read or still has no command.
typedef void (*LspCodeLensFn)(void *user, Status st, const LspCodeLens *items, isize count,
                              Str error);

// A function or method as a server's call hierarchy knows it (a
// CallHierarchyItem).
typedef struct LspCallItem {
    Str name;
    i32 kind;           // the protocol's SymbolKind (lsp_symbol_kind_name)
    Str detail;         // more about it (its signature); often empty
    Str uri;            // its document
    LspRange range;     // all of it
    LspRange selection; // its name
    Str json;           // the item as the server sent it, for lsp_calls
} LspCallItem;

// A call between two of them: the one that calls (incoming) or is called
// (outgoing), and where the calls are, in the document of the one that
// calls: `item`'s for incoming calls, that of the item asked about for
// outgoing ones.
typedef struct LspCall {
    LspCallItem item;
    const LspRange *ranges;
    isize range_count;
} LspCall;

// The answer to a question about calls. `st` is as for LspLocationsFn, with
// the calls, of which there may be none, when it is CX_OK; an item that cannot
// be read (no name or no document) is left out.
typedef void (*LspCallsFn)(void *user, Status st, const LspCall *items, isize count, Str error);

// The answer to a raw JSON-RPC request. `st` is as for LspLocationsFn; with
// CX_OK, `result_json` is the raw JSON text of `result` (or "null" if the
// server returned null).
typedef void (*LspRawFn)(void *user, Status st, Str result_json, Str error);

// One change to a document: the text in `range` (in the document as it
// was just before this change) becomes `text`.
typedef struct LspChange {
    LspRange range;
    Str text;
} LspChange;

// A question waiting for its answer.
typedef struct LspPending {
    i64 id; // 0: this slot is free
    int kind;
    union { // who is told the answer, by `kind`
        LspLocationsFn locations;
        LspEditsFn edits;
        LspSymbolsFn symbols;
        LspWorkspaceEditFn workspace_edit;
        LspPrepareRenameFn prepare_rename;
        LspSignatureFn signature;
        LspRangesFn ranges;
        LspCodeActionsFn code_actions;
        LspDoneFn done;
        LspInlayHintsFn inlay_hints;
        LspWorkspaceDiagnosticsFn workspace_diagnostics;
        LspDiagnosticReportFn diagnostic_report;
        LspTokensFn tokens;
        LspCallsFn calls;
        LspCodeLensFn code_lenses;
        LspRawFn raw;
    };
    void *user;
    LspHoverFn hover;
    LspCompletionFn completion;
    u64 timeout_ms; // how long it is waited for; 0: as long as the client's `timeout_ms`
    u64 deadline;   // when it is given up on, on the loop's clock
} LspPending;

#define LSP_PENDING_MAX 64

// A piece of work the server is doing and says how far it has got ("indexing").
typedef struct LspProgress {
    bool active; // this slot is in use
    char token[48];
    char title[64];
    char message[96]; // what it is at the moment, often empty
    i32 percentage;   // -1 if the server does not say
    u64 stamp;        // later work has a higher one
} LspProgress;

#define LSP_PROGRESS_MAX 4
// The most characters a server is heeded in saying that typing them asks
// for completions.
#define LSP_TRIGGERS_MAX 16
// The most bytes of one of those kept, with its NUL; a longer one is left out.
#define LSP_TRIGGER_BYTES 8
// How many bytes of command names (executeCommandProvider) are kept.
#define LSP_COMMANDS_BYTES 4096
// How much of what the server logs and writes to its error stream is kept.
#define LSP_LOG_BYTES KB(64)
// How long a server is given to answer, unless told otherwise.
#define LSP_TIMEOUT_MS 20000

struct LspClient {
    LspState state;
    char name[64];        // the program's name, for messages
    char failure[240];    // why it is LSP_FAILED
    LspEncoding encoding; // how the server counts along a line
    // What the server said it can do.
    bool sync_incremental; // it takes changes; otherwise it wants the whole text each time
    bool sync_none;        // it does not want to be told of documents at all
    bool can_locate[LSP_LOCATION_KIND_COUNT]; // the questions about places it answers
    bool can_format;                          // it formats whole documents
    bool can_format_range;                    // it formats stretches of them
    bool can_highlight; // it names where in a document the thing at a place is
    bool can_hover;                           // it says what the thing at a place is
    bool can_document_symbols;                // it lists the symbols of a document
    bool can_workspace_symbols;               // it finds symbols in the project by name
    bool can_rename;                          // it renames things
    bool can_prepare_rename; // and says beforehand whether, and what, it would rename
    bool can_signature;                       // it says what call a place is in
    // The characters whose typing is worth asking about a call after, each
    // one code point (a trigger of several is left out).
    u32 signature_triggers[LSP_TRIGGERS_MAX];
    i32 signature_trigger_count;
    bool can_complete;                        // it offers completions
    bool can_resolve;                         // and says more of one when asked
    // What it says should ask it for completions when typed, each one
    // character or more ("." or "->"), NUL-terminated.
    char triggers[LSP_TRIGGERS_MAX][LSP_TRIGGER_BYTES];
    i32 trigger_count;
    bool save;      // it wants to hear that a document was saved
    bool save_text; // and with its text
    bool can_code_action;         // it offers code actions
    bool can_resolve_code_action; // and says more of one when asked
    bool can_inlay_hint;          // it gives inlay hints
    // It says what is wrong across the project when asked (pull diagnostics).
    bool can_workspace_diagnostics;
    // It says what is wrong with one document when asked (pull diagnostics).
    bool can_pull_diagnostics;
    // The names of the commands it runs for workspace/executeCommand, each
    // ended by a NUL, `commands_len` bytes in all (a name that does not fit
    // is left out).
    char commands[LSP_COMMANDS_BYTES];
    isize commands_len;
    // It says what each name of a whole document is (semantic tokens), and
    // also as changes to its last answer (`can_tokens_delta`). What its
    // numbers for a token's type and for the bits of its modifiers stand for
    // (its legend), in `arena`: no more than 32 modifiers are kept.
    bool can_tokens;
    bool can_tokens_delta;
    const Str *token_types;
    isize token_type_count;
    const Str *token_modifiers;
    isize token_modifier_count;
    bool can_call_hierarchy; // it says what calls what
    bool can_code_lens;         // it attaches commands to stretches of documents (code lenses)
    bool can_resolve_code_lens; // and gives a lens's command only when asked

    Loop *loop;
    Process *process;
    // Started when something is first waited for, and stopped when nothing
    // is; it fires at the earliest deadline among `pending`, or before.
    LoopTimer *timer;
    u64 timer_at;   // when `timer` fires, on the loop's clock
    u64 timeout_ms; // how long the server has to answer anything
    LspEvents events;
    LspFrame frame;
    Arena arena; // what lasts as long as the client: the root it was given
    // The message being sent and the message being read, each reset for
    // every message. Two, so that what an answer holds is still there
    // while its owner, told of it, sends something of its own.
    Arena message;
    Arena incoming;
    Str root_uri;
    i64 next_id;
    LspPending pending[LSP_PENDING_MAX];
    // The last line the program wrote to its error stream, to show if it dies.
    LastLine last_error;
    // What the language says its server is configured with: parsed from the
    // text given at the start, in `arena`; NULL if nothing is said.
    struct yyjson_val *settings;
    // The work it reports on, which ends when it does or the server stops.
    LspProgress progress[LSP_PROGRESS_MAX];
    u64 progress_stamp;
    // While the progress event is told of work that has just ended: that
    // work, `active`, with the message it ended with, if any. Otherwise not
    // `active`.
    LspProgress progress_ended;
    // The last LSP_LOG_BYTES of what it logged (window/logMessage, a line
    // each) and wrote to its error stream, in the order they came; kept in
    // `arena`, so until the client is started again or destroyed.
    ByteRing log;
};

// Starts the program `command` (its name or path, then its arguments) and
// greets it. `root` is the full path of the directory the project is in.
// `settings` is the text of a JSON object (empty for none): the server is
// given it as its initialisation options, and the part of it that each
// section it asks for names. It is copied.
// `timeout_ms` is how long the server has to answer anything, the greeting
// among them (LSP_TIMEOUT_MS if there is no reason to differ).
// `c` must be zeroed, or stopped. On failure nothing is running and `err`
// says why; CX_ERR_NOT_FOUND if there is no such program.
MUST_CHECK Status lsp_client_start(LspClient *c, Loop *loop, const Str *command,
                                   isize command_count, Str root, Str settings, u64 timeout_ms,
                                   const LspEvents *events, Err *err);

// The work the server has begun most recently and not finished, or NULL if
// none. Valid until the next event.
const LspProgress *lsp_client_progress(const LspClient *c);

// Asks the server to end, the polite way. It is LSP_STOPPED once it has,
// or once the time limit has passed twice over (to answer, then to go),
// when it is ended. A server not yet ready, or already failed, is simply
// ended.
void lsp_client_stop(LspClient *c);

// Ends the server now if it is running and frees everything. Questions
// still waiting are answered CX_ERR_CANCELLED. No event is sent. Safe on
// a zeroed client.
void lsp_client_destroy(LspClient *c);

// --- Documents -----------------------------------------------------------------
//
// All of these need LSP_READY (CX_ERR_BUSY otherwise) and are sent at once.
// `uri` names the document (lsp/uri.h); `version` must grow with every
// change to it.

// The document is open in the editor, with this text.
MUST_CHECK Status lsp_did_open(LspClient *c, Str uri, Str language, i64 version, Rope text);
// It changed: the changes, in the order they were made. Only for a server
// that takes changes (`sync_incremental`).
MUST_CHECK Status lsp_did_change(LspClient *c, Str uri, i64 version, const LspChange *changes,
                                 isize count);
// It changed, and this is all of it now.
MUST_CHECK Status lsp_did_change_whole(LspClient *c, Str uri, i64 version, Rope text);
// It was saved, with this text. Sent only if the server asked to hear of
// saves, and the text only if it asked for that too.
MUST_CHECK Status lsp_did_save(LspClient *c, Str uri, Rope text);
MUST_CHECK Status lsp_did_close(LspClient *c, Str uri);

// --- Questions -----------------------------------------------------------------

// Where are the places of this `kind` for the thing at `position` (where
// it is defined, where it is used)? `fn` is called exactly once, later,
// unless this returns an error: CX_ERR_BUSY if the server is not ready or
// too many questions are waiting, CX_ERR_UNSUPPORTED if it said it cannot
// answer this one.
MUST_CHECK Status lsp_locations(LspClient *c, LspLocationKind kind, Str uri, LspPosition position,
                                LspLocationsFn fn, void *user);

// How should the document be laid out: all of it, or with `range` the
// stretch of it in `*range` (which the server may edit a little beyond)?
// `tab_size` is the columns of one level of indentation, `insert_spaces`
// whether it is made of spaces. `fn` is called as for lsp_locations;
// CX_ERR_UNSUPPORTED if the server said it cannot format that much
// (`can_format`, `can_format_range`). `timeout_ms` is how long to wait for
// the answer (0: as long as for anything).
MUST_CHECK Status lsp_format(LspClient *c, Str uri, const LspRange *range, i32 tab_size,
                             bool insert_spaces, u64 timeout_ms, LspEditsFn fn, void *user);

// Where in the document is the thing at `position` named (its uses, its
// definition)? `fn` is called as for lsp_locations with the stretches, in the
// order the server gives them; CX_ERR_UNSUPPORTED if the server said it
// cannot answer this.
MUST_CHECK Status lsp_document_highlight(LspClient *c, Str uri, LspPosition position,
                                         LspRangesFn fn, void *user);

// What inlay hints are there in the stretch `range` of the document? `fn` is
// called as for lsp_locations; CX_ERR_UNSUPPORTED if the server said it
// cannot answer this (`can_inlay_hint`).
MUST_CHECK Status lsp_inlay_hints(LspClient *c, Str uri, LspRange range, LspInlayHintsFn fn,
                                  void *user);

// What call is `position` in, and which of its parameters is being written?
// `fn` is called as for lsp_locations; CX_ERR_UNSUPPORTED if the server said
// it cannot answer this. `timeout_ms` as for lsp_format.
MUST_CHECK Status lsp_signature_help(LspClient *c, Str uri, LspPosition position, u64 timeout_ms,
                                     LspSignatureFn fn, void *user);

// Can the thing at `position` be renamed, and what would be? `fn` is called
// as for lsp_locations; CX_ERR_UNSUPPORTED if the server does not say
// beforehand (`can_prepare_rename`), when lsp_rename may still be asked.
MUST_CHECK Status lsp_prepare_rename(LspClient *c, Str uri, LspPosition position,
                                     LspPrepareRenameFn fn, void *user);
// What edits, across the workspace, would rename the thing at `position`
// to `name`? `fn` is called as for lsp_locations; CX_ERR_UNSUPPORTED if the
// server said it cannot rename.
MUST_CHECK Status lsp_rename(LspClient *c, Str uri, LspPosition position, Str name,
                             LspWorkspaceEditFn fn, void *user);

// What is the thing at `position` (its type, its documentation)? `fn` is
// called as for lsp_locations; CX_ERR_UNSUPPORTED if the server said it
// cannot answer this.
MUST_CHECK Status lsp_hover(LspClient *c, Str uri, LspPosition position, LspHoverFn fn,
                            void *user);

// What are the symbols of the document? The answer is flat, whichever shape
// the server gives it in. `fn` is called as for lsp_locations;
// CX_ERR_UNSUPPORTED if the server said it cannot answer this.
MUST_CHECK Status lsp_document_symbols(LspClient *c, Str uri, LspSymbolsFn fn, void *user);

// Which symbols of the project have a name like `query` (what "like" is,
// the server says)? `fn` is called as for lsp_locations; a symbol whose
// place the server leaves to be found has its range at the document's start.
// CX_ERR_UNSUPPORTED if the server said it cannot answer this.
MUST_CHECK Status lsp_workspace_symbols(LspClient *c, Str query, LspSymbolsFn fn, void *user);

// What is wrong across the project, in files open or not (workspace/diagnostic)?
// Nothing is said of earlier answers, so every report is whole. `fn` is called
// as for lsp_locations; CX_ERR_UNSUPPORTED if the server said it cannot answer
// this (`can_workspace_diagnostics`).
MUST_CHECK Status lsp_workspace_diagnostics(LspClient *c, LspWorkspaceDiagnosticsFn fn,
                                            void *user);

// What is wrong with this one document (textDocument/diagnostic)? `previous`
// is the `result_id` of the last answer about it, or empty. `fn` is called as
// for lsp_locations; CX_ERR_UNSUPPORTED if the server said it cannot answer
// this (`can_pull_diagnostics`).
MUST_CHECK Status lsp_diagnostic(LspClient *c, Str uri, Str previous, LspDiagnosticReportFn fn,
                                 void *user);

// What is each name and word of the document (semantic tokens, all of it)?
// `previous` is the `result_id` of the last answer about it that has been
// kept, or empty: given one, a server that can (`can_tokens_delta`) may answer
// with changes to that answer. `fn` is called as for lsp_locations;
// CX_ERR_UNSUPPORTED if the server said it cannot answer this (`can_tokens`).
MUST_CHECK Status lsp_semantic_tokens(LspClient *c, Str uri, Str previous, LspTokensFn fn,
                                      void *user);

// What function or method is at `position`, as call hierarchy knows it
// (textDocument/prepareCallHierarchy)? `fn` is called as for lsp_locations
// with the items, which have no ranges; CX_ERR_UNSUPPORTED if the server said
// it cannot answer this (`can_call_hierarchy`).
MUST_CHECK Status lsp_prepare_calls(LspClient *c, Str uri, LspPosition position, LspCallsFn fn,
                                    void *user);
// What calls the item `item` (LspCallItem.json), with `incoming`, or what does
// it call? `fn` is called as for lsp_locations; CX_ERR_UNSUPPORTED as for
// lsp_prepare_calls, and CX_ERR_INVALID_ARG if `item` cannot be read.
MUST_CHECK Status lsp_calls(LspClient *c, Str item, bool incoming, LspCallsFn fn, void *user);

// What code lenses has the document (textDocument/codeLens)? `fn` is called as
// for lsp_locations; CX_ERR_UNSUPPORTED if the server said it gives none
// (`can_code_lens`).
MUST_CHECK Status lsp_code_lenses(LspClient *c, Str uri, LspCodeLensFn fn, void *user);
// What is the command of `lens` (LspCodeLens.json)? `fn` is called as for
// lsp_locations, with that one lens; CX_ERR_UNSUPPORTED if the server said it
// cannot say more of a lens (`can_resolve_code_lens`), CX_ERR_INVALID_ARG
// if `lens` cannot be read. A lens's command is run with lsp_execute_command.
MUST_CHECK Status lsp_code_lens_resolve(LspClient *c, Str lens, LspCodeLensFn fn, void *user);

// Gives up on the question that was asked with `user`, if it is waiting:
// the server is told it need not answer, and `fn` is not called. Does
// nothing if there is none.
void lsp_cancel(LspClient *c, const void *user);

// The name of a SymbolKind ("Function"), or "Symbol" for one not known.
const char *lsp_symbol_kind_name(i32 kind);

// What could the word being typed at `position` be completed with?
// `trigger` is what was typed that asks (one of `triggers`), or empty if the
// person asked. `fn` is called as for lsp_locations; CX_ERR_UNSUPPORTED if the
// server said it cannot complete.
MUST_CHECK Status lsp_completion(LspClient *c, Str uri, LspPosition position, Str trigger,
                                 LspCompletionFn fn, void *user);
// What more does the server say of the item it sent as `data`
// (LspCompletionItem.data): its documentation, the edits that go with it.
// `fn` is called as for lsp_locations, with that one item;
// CX_ERR_UNSUPPORTED if the server said it cannot say more.
MUST_CHECK Status lsp_completion_resolve(LspClient *c, Str data, LspCompletionFn fn, void *user);

// What can be done with `range` of the document (a fix, a refactoring)?
// `diagnostics` are those of the server's diagnostics that the range
// overlaps, with their places in the text as the server now knows it. `fn`
// is called as for lsp_locations; CX_ERR_UNSUPPORTED if the server said it
// offers no code actions.
MUST_CHECK Status lsp_code_actions(LspClient *c, Str uri, LspRange range,
                                   const LspDiagnostic *diagnostics, isize count,
                                   LspCodeActionsFn fn, void *user);
// What more does the server say of `action` (LspCodeAction.json): the edits it
// makes. `fn` is called as for lsp_locations, with that one action;
// CX_ERR_UNSUPPORTED if the server said it cannot say more.
MUST_CHECK Status lsp_code_action_resolve(LspClient *c, Str action, LspCodeActionsFn fn,
                                          void *user);
// The edits of `action` (LspCodeAction.json), read into `a`: CX_OK with them,
// of which there may be none, or as LspWorkspaceEditFn says, with why in
// `error`.
MUST_CHECK Status lsp_code_action_edit(Arena *a, Str action, LspWorkspaceEdit *out, Str *error);
// Asks the server to run the command of `action` (LspCodeAction.json, one
// that has one): workspace/executeCommand. What it does is its own affair; it
// usually asks for edits (LspEvents.apply_edit) before it answers. `fn` is
// called as for lsp_locations; CX_ERR_INVALID_ARG if the command cannot be read.
MUST_CHECK Status lsp_execute_command(LspClient *c, Str action, LspDoneFn fn, void *user);
// Asks the server to run its command `name` with `arguments`, the text of a
// JSON array (empty for none). CX_ERR_UNSUPPORTED if the server does not list
// the command (LspClient.commands); CX_ERR_INVALID_ARG if `arguments` is not
// a JSON array. `fn` is called as for lsp_locations.
MUST_CHECK Status lsp_workspace_command(LspClient *c, Str name, Str arguments, LspDoneFn fn,
                                        void *user);

// Sends an arbitrary JSON-RPC request `method` with `params_json` (valid JSON
// text, or empty to omit "params") to a ready server. Calls `cb` with the raw
// JSON text of `result` (or "null" if the server returned null) on CX_OK, or
// an error status and message. `timeout_ms` is how long to wait (0: the
// client's default).
MUST_CHECK Status lsp_client_request(LspClient *c, Str method, Str params_json, u64 timeout_ms,
                                     LspRawFn cb, void *user);

// Questions sent and not yet answered, for tests and leak checks.
isize lsp_client_pending(const LspClient *c);

#endif
