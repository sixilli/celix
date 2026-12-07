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

typedef struct LanguageServers {
    LanguageServer items[LANGUAGE_SERVERS_MAX];
    bool full_said; // that there is no room for another has been said
    bool memory_said; // that a server could not be set up for lack of memory has been said
    // Questions about places sent and not yet answered. Servers answer in
    // the order asked, and only the answer to the last is acted on: the
    // one that leaves none waiting. `waiting_encoding` is how its server
    // counts along a line.
    isize waiting;
    LspEncoding waiting_encoding;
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

// Asks the server where the thing under the cursor is defined, and goes
// there when it answers: straight there if it is one place, through a
// picker if several. Says in the message line why not, if it cannot ask.
MUST_CHECK Status language_servers_goto_definition(Editor *ed);

// The name of the server of the document being edited and how it is
// doing ("clangd: starting"), for the status line; empty if it has none,
// or if it is ready, which is the usual case and not worth the room.
Str language_servers_status(Editor *ed);

#endif
