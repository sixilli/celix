// LanguageServers: the language servers the editor is talking to, and
// keeping each of them in step with the documents of its language.
//
// A server is started for a language and a workspace (editor/workspace.h)
// the first time a file of that language from that workspace is shown,
// once the event loop is running, and if languages.toml names a server for
// it. Documents are opened in it when it is ready, it is told of every
// change before the next frame is drawn, and what it says is wrong with
// them goes into each document's diagnostics.
//
// Everything is on the main thread. The client (lsp/client.h) speaks the
// protocol; this module is what the editor does with it.
#ifndef CELIX_EDITOR_LANGUAGE_SERVERS_H
#define CELIX_EDITOR_LANGUAGE_SERVERS_H

#include "base/base.h"
#include "lsp/client.h"
#include "lsp/position.h"
#include "mem/arena.h"
#include "syntax/language.h"

typedef struct Editor Editor;
typedef struct Buffer Buffer;

// More servers than this at once is more projects and languages than one
// session is for; the next is not started, and that is said.
#define LANGUAGE_SERVERS_MAX 16

typedef struct LanguageServer {
    Editor *ed;
    Language *language; // NULL while the slot is unused
    Arena arena;        // `root`; reserved when the slot is first used
    Str root;           // the workspace it was started for: a full path
    LspClient client;
    // Grows each time the server is started, so that documents opened in
    // an earlier run of it are seen to need opening again.
    u32 generation;
    // It could not be started (it is not installed, say). Not tried again
    // until asked to (:lsp-restart).
    bool start_failed;
} LanguageServer;

// What a buffer is to the language servers.
typedef struct BufferServer {
    // The language `server` was looked for for; when the document's
    // language changes, it is looked for again.
    Language *language;
    LanguageServer *server; // the server for its language and workspace, if any
    u32 opened;             // the server's generation it was opened in; 0 if not open
    i64 version;            // the version the server was last told of
} BufferServer;

// A place a server has pointed to, kept for the picker that offers them.
typedef struct ServerPlace {
    Str path;
    LspPosition position;
    LspEncoding encoding;
} ServerPlace;

// A question about places sent to a server and not yet answered: what
// was asked, and what must still hold for the answer to be acted on.
typedef struct ServerQuestion {
    Editor *ed; // NULL while the slot is free
    LspLocationKind kind;
    LspEncoding encoding; // how the server asked counts along a line
    u64 sequence;         // which of all the questions asked this one was
    i32 window;           // the id of the window asked from
    i32 buffer;           // the id of the buffer it showed
    isize revision;       // the revision of its text then
    isize history_drops;  // and the document's `history_drops`, which give it meaning
} ServerQuestion;

// Questions about places that may wait at once, over all servers. A
// person asks one at a time; more than this waiting means a server has
// stopped answering.
#define LANGUAGE_SERVERS_QUESTIONS_MAX 8

typedef struct LanguageServers {
    LanguageServer items[LANGUAGE_SERVERS_MAX];
    bool full_said; // that there is no room for another has been said
    bool memory_said; // that a server could not be set up for lack of memory has been said
    // Only the answer to the question asked last is acted on, whichever
    // server it was put to, and only if the text asked about is still
    // the text being edited: `asked` is that question's sequence.
    ServerQuestion questions[LANGUAGE_SERVERS_QUESTIONS_MAX];
    u64 asked;
    Arena places_arena; // `places`; reserved when first needed
    ServerPlace *places;
    isize place_count;
} LanguageServers;

// Starts what needs starting, opens what needs opening, and tells each
// server of the changes made since it was last told. Called before every
// frame; cheap when there is nothing to do.
void language_servers_sync(Editor *ed);

// The document of `b` has been saved: its server is told.
void language_servers_saved(Editor *ed, Buffer *b);
// `b` is about to close: its server is told.
void language_servers_closing(Editor *ed, Buffer *b);

// Ends every server, at once, and lets go of everything.
void language_servers_destroy(Editor *ed);

// Stops the server of the document being edited, and starts it again;
// one that could not be started is tried again. Says how it went in the
// message line.
MUST_CHECK Status language_servers_restart(Editor *ed);
// Stops the server of the document being edited, politely.
MUST_CHECK Status language_servers_stop(Editor *ed);

// Asks the server for the places of `kind` for the thing under the cursor
// (where it is defined, where it is used), and goes there when it
// answers, in the window that asked: straight there if it is one place,
// leaving the window being edited as it is, or through a picker if several,
// for which the window that asked becomes the one being edited. The answer
// is dropped if by then that window has closed, shows another buffer, or
// its text has changed, if the editor is not in normal or select mode, or if
// another such question has been asked. Says in the message line why not,
// if it cannot ask.
MUST_CHECK Status language_servers_goto(Editor *ed, LspLocationKind kind);

// The name of the server of `b`'s document and how it is doing ("clangd:
// starting"), for the status line; empty if it has none, or if it is ready,
// which is the usual case and not worth the room.
Str language_servers_status(Editor *ed, const Buffer *b);

#endif
