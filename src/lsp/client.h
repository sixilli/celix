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
// the function given with it. A server that never answers is never
// answered for (see README, Language servers).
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
// If the program cannot be started, dies, or sends what cannot be read,
// the state becomes LSP_FAILED, with the reason in `failure`.
#ifndef CELIX_LSP_CLIENT_H
#define CELIX_LSP_CLIENT_H

#include "base/base.h"
#include "core/last_line.h"
#include "core/rope.h"
#include "lsp/frame.h"
#include "lsp/position.h"
#include "mem/arena.h"
#include "platform/loop.h"
#include "platform/process.h"

typedef struct LspClient LspClient;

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

// Something a server has to say about a stretch of a document.
typedef struct LspDiagnostic {
    LspRange range;
    LspSeverity severity;
    Str message;
    Str source; // who says so ("clang"), often empty
} LspDiagnostic;

// A place in a file.
typedef struct LspLocation {
    Str uri;
    LspRange range;
} LspLocation;

// What a client tells its owner unasked. Any may be NULL. What they are
// given (strings, arrays) is good only until they return.
typedef struct LspEvents {
    void *user;
    // The state changed: look at `c->state`.
    void (*state_changed)(void *user, LspClient *c);
    // The server's whole list of what is wrong with a document; it
    // replaces any earlier list for that document. An empty list means
    // nothing is.
    void (*diagnostics)(void *user, LspClient *c, Str uri, const LspDiagnostic *items, isize count);
    // Something the server wants the user to read.
    void (*message)(void *user, LspClient *c, bool is_error, Str text);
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
// CX_ERR_CANCELLED if the client ended before the server answered; or
// another error, with the server's own words in `error`.
typedef void (*LspLocationsFn)(void *user, Status st, const LspLocation *items, isize count,
                               Str error);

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
    LspLocationsFn locations;
    void *user;
} LspPending;

#define LSP_PENDING_MAX 64

struct LspClient {
    LspState state;
    char name[64];        // the program's name, for messages
    char failure[240];    // why it is LSP_FAILED
    LspEncoding encoding; // how the server counts along a line
    // What the server said it can do.
    bool sync_incremental; // it takes changes; otherwise it wants the whole text each time
    bool sync_none;        // it does not want to be told of documents at all
    bool can_locate[LSP_LOCATION_KIND_COUNT]; // the questions about places it answers

    Process *process;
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
};

// Starts the program `command` (its name or path, then its arguments) and
// greets it. `root` is the full path of the directory the project is in.
// `c` must be zeroed, or stopped. On failure nothing is running and `err`
// says why; CX_ERR_NOT_FOUND if there is no such program.
MUST_CHECK Status lsp_client_start(LspClient *c, Loop *loop, const Str *command,
                                   isize command_count, Str root, const LspEvents *events,
                                   Err *err);

// Asks the server to end, the polite way. It is LSP_STOPPED once it has.
// A server not yet ready, or already failed, is simply ended.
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
MUST_CHECK Status lsp_did_save(LspClient *c, Str uri);
MUST_CHECK Status lsp_did_close(LspClient *c, Str uri);

// --- Questions -----------------------------------------------------------------

// Where are the places of this `kind` for the thing at `position` (where
// it is defined, where it is used)? `fn` is called exactly once, later,
// unless this returns an error: CX_ERR_BUSY if the server is not ready or
// too many questions are waiting, CX_ERR_UNSUPPORTED if it said it cannot
// answer this one.
MUST_CHECK Status lsp_locations(LspClient *c, LspLocationKind kind, Str uri, LspPosition position,
                                LspLocationsFn fn, void *user);

// Questions sent and not yet answered, for tests and leak checks.
isize lsp_client_pending(const LspClient *c);

#endif
