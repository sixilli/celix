// LanguageServers: the language servers the editor is talking to, and
// keeping each of them in step with the documents of its language.
//
// A server is started for a language and a workspace (editor/workspace.h)
// the first time a file of that language from that workspace is loaded,
// once the event loop is running, and if languages.toml names a server for
// it. Documents are opened in it when it is ready, it is told of every
// change before the next frame is drawn, and what it says is wrong with
// them goes into each document's diagnostics. A server none of whose files
// is left is stopped, and its place is free for another; so is that of one
// that could not be started, when there is no other place.
//
// Everything is on the main thread. The client (lsp/client.h) speaks the
// protocol; this module is what the editor does with it.
#ifndef CELIX_EDITOR_LANGUAGE_SERVERS_H
#define CELIX_EDITOR_LANGUAGE_SERVERS_H

#include "base/base.h"
#include "core/array.h"
#include "lsp/client.h"
#include "editor/picker.h"
#include "lsp/position.h"
#include "mem/arena.h"
#include "syntax/language.h"

typedef struct Editor Editor;
typedef struct Buffer Buffer;

// More servers than this at once is more projects and languages than one
// session is for; the next is not started, and that is said.
#define LANGUAGE_SERVERS_MAX 16

// A server that crashes this many times in a row, each soon after it was
// started, is not started again until asked to (:lsp-restart).
#define LANGUAGE_SERVERS_RESTARTS_MAX 3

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
    // No file is left that it serves, and it has been asked to end: the slot
    // is free once it has, and no file is given it in the meantime.
    bool retiring;
    // Starting it again after a crash: whether it was ready in this run
    // (a server that fails while being greeted is not started again), when
    // this run began on the loop's clock, how many crashes in a row it has
    // been started again after, and the timer that will, while one waits.
    bool was_ready;
    u64 started_ms;
    u32 restarts;
    LoopTimer *restart_timer;
} LanguageServer;

// What a buffer is to the language servers.
typedef struct BufferServer {
    // The language `server` was looked for for; when the document's
    // language changes, it is looked for again.
    Language *language;
    LanguageServer *server; // the server for its language and workspace, if any
    u32 opened;             // the server's generation it was opened in; 0 if not open
    i64 version;            // the version the server was last told of
    // A save has dealt with formatting the document as it stood at revision
    // `settled_revision` (of history drop `settled_drops`), whether it did
    // or not: until the document is saved or changes, it is not asked again.
    bool settled;
    isize settled_revision;
    isize settled_drops;
} BufferServer;

// A place a server has pointed to, kept for the picker that offers them.
typedef struct ServerPlace {
    Str path;
    LspPosition position;
    LspEncoding encoding;
} ServerPlace;

// How long a save waits for the formatting it asked for before it goes on
// without.
#define LANGUAGE_SERVERS_SAVE_WAIT_MS 1000

// A question sent to a server and not yet answered: what was asked, and
// what must still hold for the answer to be acted on.
typedef struct ServerQuestion {
    Editor *ed;           // NULL while the slot is free
    LspLocationKind kind; // for a question about places

    LspEncoding encoding; // how the server asked counts along a line
    u64 sequence;         // which of all the questions asked this one was
    i32 window;           // the id of the window asked from
    i32 buffer;           // the id of the buffer it showed
    isize revision;       // the revision of its text then
    isize history_drops;  // and the document's `history_drops`, which give it meaning
    isize cursor;         // hover, completion, whether to rename: where the primary cursor was
} ServerQuestion;

// A question about the call the cursor is in, not yet answered. These have a
// pool of their own: they are asked while typing, and an answer is of use
// only if the cursor is still in the call, whatever else has been asked.
typedef struct SignatureQuestion {
    Editor *ed;   // NULL while the slot is free
    u64 sequence; // which of the signature questions this one was
    i32 window;   // the id of the window asked from
    i32 buffer;   // the id of the buffer it showed
    isize anchor; // where the call's opening bracket was
    bool typed;   // typing asked it: an answer that cannot be used is not said
} SignatureQuestion;

#define LANGUAGE_SERVERS_SIGNATURES_MAX 4

// A question asked while typing (completion). Its answer is wanted, unlike
// the others', in insert mode: while the window that asked is being edited
// and only the word that starts at `from` has been typed on (still_typing).
typedef struct TypingQuestion {
    ServerQuestion question; // `ed` is NULL while the slot is free
    LanguageServer *server;  // the one asked
    isize from;
    Rope text;    // the text asked about, retained while the slot is taken
    bool invoked; // the person asked, and is told what goes wrong
    // It asks more of the completion `item` (ServerCompletions), and has no
    // text: it is part of the completion question asked last.
    bool resolving;
    isize item;
} TypingQuestion;

// Questions asked while typing that may wait at once: one for the word, one
// for the item selected, and room for those given up on and not yet gone.
#define LANGUAGE_SERVERS_TYPING_MAX 4

// What a server last offered to complete a word with, as the menu
// (editor/menu.h) shows it: the items, in `arena`, and the question they
// answer, which holds the text it was about.
typedef struct ServerCompletions {
    Arena arena; // reserved when first needed
    LspCompletionItem *items;
    isize count;
    bool incomplete; // typing more asks again
    TypingQuestion asked;
} ServerCompletions;

// What a server last offered to do with the text (code actions), as the menu
// (editor/menu.h) shows them: the actions, in `arena`, and the server that
// offered them, in the run `generation` of it.
typedef struct ServerCodeActions {
    Arena arena; // reserved when first needed
    LspCodeAction *items;
    isize count;
    LanguageServer *server;
    u32 generation;
} ServerCodeActions;

// Questions about places that may wait at once, over all servers. A
// person asks one at a time; more than this waiting means a server has
// stopped answering.
#define LANGUAGE_SERVERS_QUESTIONS_MAX 8

typedef struct LanguageServers {
    LanguageServer items[LANGUAGE_SERVERS_MAX];
    bool full_said; // that there is no room for another has been said
    bool memory_said; // that a server could not be set up for lack of memory has been said
    // The languages whose server was said not to be installed, so that it is
    // said once and not for every file or project. A language past the room
    // there is for them is said again.
    Language *missing_said[LANGUAGE_SERVERS_MAX];
    isize missing_said_count;
    bool quitting;    // language_servers_quit has been called: nothing is started or said
    // Only the answer to the question asked last is acted on, whichever
    // server it was put to, and only if the text asked about is still
    // the text being edited: `asked` is that question's sequence.
    ServerQuestion questions[LANGUAGE_SERVERS_QUESTIONS_MAX];
    u64 asked;
    SignatureQuestion signatures[LANGUAGE_SERVERS_SIGNATURES_MAX];
    u64 signature_asked;
    // A save waiting for the formatting it asked for: the slot of `questions`
    // that holds that question, the command line to run again when it is
    // answered (in `save_arena`), the buffer it saves (0: every one that has
    // changes) and the window it was typed in; and what is to be said after
    // the save's own message, if the formatting did not happen.
    bool save_waiting;
    ServerQuestion *save_question;
    Arena save_arena;
    Str save_line;
    i32 save_buffer;
    i32 save_window;
    char save_note[120];
    Arena places_arena; // `places`; reserved when first needed
    ServerPlace *places;
    isize place_count;
    // The workspace symbol picker while it is open: the server it asks, the
    // question waiting for an answer (a slot of `questions`), and the query
    // last asked, if any has been.
    LanguageServer *symbol_server;
    ServerQuestion *symbol_waiting;
    bool symbol_asked;
    isize symbol_query_len;
    u8 symbol_query[PICKER_QUERY_MAX];
    TypingQuestion typing[LANGUAGE_SERVERS_TYPING_MAX];
    ServerCompletions completions;
    // The selections being formatted, a question for each in `questions`, all
    // with the sequence `format_sequence` (0: none is, or they have been given
    // up on); `format_waiting` of them not yet answered, and the edits of those
    // that have been, in `format_arena`, to make together once all are.
    u64 format_sequence;
    isize format_waiting;
    Arena format_arena; // reserved when first needed
    ARRAY_OF(LspEdit) format_edits;
    ServerCodeActions code_actions;
} LanguageServers;

// Starts what needs starting, opens what needs opening, and tells each
// server of the changes made since it was last told. Called before every
// frame; cheap when there is nothing to do.
void language_servers_sync(Editor *ed);

// The document of `b` has been saved: its server is told.
void language_servers_saved(Editor *ed, Buffer *b);
// `b` is about to close: its server is told.
void language_servers_closing(Editor *ed, Buffer *b);

// The editor is quitting: every server is asked to end, politely, and
// this waits for them while the loop runs, but at most half a second.
// Those still running then are left to language_servers_destroy, or to
// the loop's end. Nothing is started again or said from now on.
void language_servers_quit(Editor *ed);

// Ends every server, at once, and lets go of everything.
void language_servers_destroy(Editor *ed);

// Stops the server of the document being edited, and starts it again;
// one that could not be started is tried again. Says how it went in the
// message line.
MUST_CHECK Status language_servers_restart(Editor *ed);
// Stops the server of the document being edited, politely.
MUST_CHECK Status language_servers_stop(Editor *ed);
// Shows what the server of the document being edited has logged and written
// to its error stream, the last 64 KB of it, in a new read-only scratch
// buffer, which counts as saved, with the cursor at the end. Says in the
// message line if there is none, or no server.
MUST_CHECK Status language_servers_log(Editor *ed);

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

// Asks the server to format the document being edited, and applies its
// edits when it answers, as one undo step; dropped as language_servers_goto's
// answer is. Says in the message line why not, if it cannot ask.
MUST_CHECK Status language_servers_format(Editor *ed);

// The `format_selections` command: asks the server to format each selection
// of the document being edited, a question for each, and when all have been
// answered makes their edits together, as one undo step, or none of them if
// any answer is an error, cannot be read, or overlaps another. Dropped as
// language_servers_goto's answer is. Says in the message line why not, if it
// cannot ask (the server cannot format a stretch of a document, or there are
// more selections than questions that may wait).
MUST_CHECK Status language_servers_format_selections(Editor *ed);

// The `select_references_to_symbol_under_cursor` command: asks the server
// where in the document the thing under the primary cursor is named, and
// selects each place, the one the cursor was in primary (or the first, if it
// was in none), in the window that asked. If there are none, that is said and
// the selections stay. Dropped as language_servers_goto's answer is.
MUST_CHECK Status language_servers_highlight(Editor *ed);

// The `rename_symbol` command: opens the command line for a new name for
// the thing under the cursor, holding its name now: what the server says
// it is, if it can say beforehand, otherwise the word under the cursor. If
// the server says there is nothing there to rename, that is said instead.
// The server's answer is dropped as language_servers_hover's is.
MUST_CHECK Status language_servers_rename_symbol(Editor *ed);
// Asks the server to rename the thing under the cursor to `name`, and makes
// its edits when it answers, across files, all or none, each file's as one
// undo step; a file not open is read into a buffer no window shows, and
// left unsaved. The answer is dropped as language_servers_goto's is. Says
// in the message line how many edits were made in how many files, or why
// none were. The server's own requests for edits (workspace/applyEdit) are
// made the same way.
MUST_CHECK Status language_servers_rename(Editor *ed, Str name);

// The `hover` command: asks the server what the thing under the cursor is,
// and shows its answer in a popup (editor/popup.h), Markdown as its text
// without code fences. The answer is dropped, as for language_servers_goto,
// if another question has been asked, the text has changed, or the mode is
// not normal or select; and also if the window that asked is no longer the
// one being edited, or its primary cursor has moved.
MUST_CHECK Status language_servers_hover(Editor *ed);

// The `symbol_picker` command: asks the server for the symbols of the
// document being edited, and offers them in a picker, each as its kind, its
// name (with what holds it) and its line; choosing one goes to it, as a jump,
// and the preview shows it. The answer is dropped as for language_servers_goto's;
// a server that answers none says so in the message line.
MUST_CHECK Status language_servers_document_symbols(Editor *ed);

// The `workspace_symbol_picker` command: opens a picker of the symbols of
// the project the server of the document being edited knows. What is typed
// in it is asked of the server again each time it changes (the question
// before is called off), and the answer takes the place of the list; what is
// in the list is still matched against what is typed. An answer is dropped if
// another question has been asked since, or the picker is closed. Choosing a
// symbol opens its file there.
MUST_CHECK Status language_servers_workspace_symbols(Editor *ed);
// Before a command that saves is run (`line`, the command line, with
// `all_buffers` if it saves every buffer that has changes and not just the one
// being edited): if the `format-on-save` setting, or the document's language,
// says so, asks the server of a buffer to be saved to format it, and returns
// true, which means the command is not to run now: it is run again, from
// `line`, once the edits are applied, the answer is refused or does not
// come within LANGUAGE_SERVERS_SAVE_WAIT_MS, or the text has changed; and
// then it saves what there is. The editor goes on meanwhile. Only one save
// waits at a time; another is refused, with a message, until it is done.
// False if there is nothing to wait for; any buffer that could not be asked
// is saved as it is.
bool language_servers_save_wait(Editor *ed, Str line, bool all_buffers);
// After such a command has run, with its result: if a buffer was saved
// without being formatted, says so after the command's own message.
void language_servers_save_done(Editor *ed, Status st);

// The `signature_help` command: asks the server of the document being edited,
// in insert mode, what call the cursor is in (the nearest "(" before it
// that is not closed), and shows the signature in a popup above the cursor
// line, the parameter being written marked. Dropped if by then another
// signature has been asked for, the cursor has left the call, or the mode is
// no longer insert. Says in the message line why not, if it cannot ask.
MUST_CHECK Status language_servers_signature_help(Editor *ed);
// The `completion` command, in insert mode: asks the server what the word
// being typed at the primary cursor could be completed with, and offers its
// answer in the menu (editor/menu.h), sorted as the server says. Accepting an
// item puts it in place of the word at every cursor, with the edits elsewhere
// that go with it made once, as part of the undo step of the typing; a
// snippet's tab stops are then moved through (editor/snippet_session.h). The
// answer is dropped if another
// question has been asked, insert mode or the window has been left, or more
// than that word has been typed on.
MUST_CHECK Status language_servers_complete(Editor *ed);
// `codepoint` has just been typed in insert mode: if it is a character the
// server asked to be asked about the call after (a trigger character of its
// signature help), the signature is asked for as the command asks; and if the
// text before the cursor now ends with what the server says should ask for
// completions ("." or "->"), or it is the second character of a word, they are
// asked for as their command asks. Nothing is
// said if either cannot be; any question for an earlier word is given up on.
MUST_CHECK Status language_servers_typed(Editor *ed, u32 codepoint);
// After a key: puts a signature away if the mode is no longer insert, or the
// cursor has left the call it is about.
void language_servers_settle_signature(Editor *ed);

// The `code_action` command: asks the server what can be done with the primary
// selection's range (sending the diagnostics that overlap it, as the server
// sent them), and offers its answer in the menu at the cursor, in the order
// given; actions the server says are disabled are left out. Choosing one
// makes its edits as a rename's are made, then has the server run its command,
// if it has one; one with neither is first asked about again
// (codeAction/resolve) if the server can say more. The answer is dropped as
// language_servers_hover's is; the menu goes when the text changes. Says in
// the message line why not, if it cannot ask, and if there are no actions.
MUST_CHECK Status language_servers_code_actions(Editor *ed);

// The name of the server of `b`'s document and how it is doing ("clangd:
// starting"), for the status line, or when it is ready the work it says it
// is at ("clangd: indexing 42%"); empty if it has none, or if it is ready and
// idle, which is the usual case and not worth the room.
Str language_servers_status(Editor *ed, const Buffer *b);

#endif
