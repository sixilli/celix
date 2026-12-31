// LanguageServers: the language servers the editor is talking to, and
// keeping each of them in step with the documents of its language.
//
// A server is a command (a program and its arguments) run for a workspace
// (editor/workspace.h): languages that name the same command share it, as C
// and C++ share clangd. It is started the first time a file from that
// workspace of a language that names it is loaded, once the event loop is
// running. A language may name several (languages.toml); a document is
// attached to each of them. Documents are opened in each server when it is
// ready, every server is told of every change before the next frame is
// drawn, and what each says is wrong with them goes into each document's
// diagnostics, kept apart by server; what one says of a file that is not open
// in it is kept apart too, for the picker of every diagnostic, until the file
// is opened or the server stops. A question goes to the first of a
// document's servers, in the order its language names them, that can answer
// it. A server none of whose files is left is stopped, and its place is free
// for another; so is that of one that could not be started, when there is no
// other place.
//
// Everything is on the main thread, but for the decoding of a large answer
// about semantic tokens, which a worker does (platform/job.h) on a snapshot of
// the text, handing back plain spans. The client (lsp/client.h) speaks the
// protocol; this module is what the editor does with it.
#ifndef CELIX_EDITOR_LANGUAGE_SERVERS_H
#define CELIX_EDITOR_LANGUAGE_SERVERS_H

#include "base/base.h"
#include "core/array.h"
#include "lsp/client.h"
#include "editor/picker.h"
#include "editor/workspace_diagnostics.h"
#include "lsp/position.h"
#include "mem/arena.h"
#include "mem/pool.h"
#include "syntax/language.h"

typedef struct Editor Editor;
typedef struct CommandContext CommandContext;
typedef struct Buffer Buffer;
typedef struct TokensDecode TokensDecode; // semantic tokens being decoded on a worker

// More servers than this at once is more projects and languages than one
// session is for; the next is not started, and that is said.
#define LANGUAGE_SERVERS_MAX 16

// A server that crashes this many times in a row, each soon after it was
// started, is not started again until asked to (:lsp-restart).
#define LANGUAGE_SERVERS_RESTARTS_MAX 3

typedef struct LanguageServer {
    Editor *ed;
    // The language it was first started for, whose settings and time limit it
    // is given; NULL while the slot is unused.
    Language *language;
    LanguageCommand command; // what is run: views into the languages' arena
    Arena arena;             // `root`; reserved when the slot is first used
    Str root;                // the workspace it was started for: a full path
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
    // What it has said is wrong with files that are not open in it, in this
    // run; and whether it has been asked for what is wrong across the project
    // for the picker of every diagnostic, and not yet answered.
    WorkspaceDiagnostics closed;
    bool pulling;
} LanguageServer;

// The longest result id of a pulled report that is kept to be sent back; a
// server that gives longer ones is asked each time as if for the first.
#define LANGUAGE_SERVERS_RESULT_ID_MAX 120

// A server a buffer's document is attached to, and what it knows of it.
typedef struct ServerLink {
    LanguageServer *server;
    u32 opened;    // the server's generation it was opened in; 0 if not open
    i64 version;   // the version the server was last told of
    bool whole;    // a change could not be sent: the next is sent as the whole text
    // Pull diagnostics (a server that offers them): whether it has been asked
    // since the document was opened or it asked to be (`pull_known`), the
    // document's `changes` then, whether it asked to be asked again and has been
    // (`pull_retried`, once per change), and the result id of its last answer.
    bool pull_known;
    bool pull_retried;
    u64 pull_changes;
    isize pull_id_len;
    u8 pull_id[LANGUAGE_SERVERS_RESULT_ID_MAX];
} ServerLink;

// What a buffer is to the language servers.
typedef struct BufferServer {
    // The language `links` were looked for for; when the document's
    // language changes, they are looked for again.
    Language *language;
    // The servers for its language and workspace, in the order the language
    // names them; one that could not be given a place is left out.
    ServerLink links[LANGUAGE_SERVERS_NAMED_MAX];
    isize count;
    // A save has dealt with formatting the document as it stood at revision
    // `settled_revision` (of history drop `settled_drops`), whether it did
    // or not: until the document is saved or changes, it is not asked again.
    bool settled;
    isize settled_revision;
    isize settled_drops;
    // The document's inlay hints are the server's answer for its lines
    // [hints_first_line, hints_end_line) as they stood at its change
    // `hints_changes`: until the document changes, those lines need not be
    // asked about again.
    bool hints_held;
    u64 hints_changes;
    isize hints_first_line;
    isize hints_end_line;
    // Semantic tokens: the server, in its run `tokens_generation`, whose
    // answer the document's tokens and the answer it keeps are (NULL: none's);
    // and whether it has been asked since the document last changed, at its
    // change `tokens_changes`, or the theme did.
    LanguageServer *tokens_server;
    u32 tokens_generation;
    bool tokens_asked;
    u64 tokens_changes;
    // The answer being decoded on a worker for the document, which is to
    // replace its tokens when done; NULL if none is. Whatever drops or
    // replaces the tokens calls it off.
    TokensDecode *tokens_decode;
    // Code lenses, as semantic tokens: the server, in its run
    // `lens_generation`, whose answer the document's lenses are (NULL: none's);
    // and whether it has been asked since the document last changed, at its
    // change `lens_changes`, or it asked to be asked again.
    LanguageServer *lens_server;
    u32 lens_generation;
    bool lens_asked;
    u64 lens_changes;
} BufferServer;

// A question about the semantic tokens of a buffer's document, not yet answered.
typedef struct TokensQuestion {
    Editor *ed;             // NULL while the slot is free
    LanguageServer *server; // the one asked
    i32 buffer;             // the id of the buffer asked about
    i64 version;            // the version of the text the server had when asked
    u64 answer_stamp;       // the document's SemanticTokens.answer_stamp then
} TokensQuestion;

// Questions of this kind that may wait at once, over all documents.
#define LANGUAGE_SERVERS_TOKENS_MAX 8

// How long the text must be left alone before a server is asked what each
// name of it is, once opened, changed or shown.
#define LANGUAGE_SERVERS_TOKENS_DELAY_MS 100

// An answer of this many tokens or more is decoded on a worker; a smaller one
// at once. Decoding costs about 0.23 us a token (bench/micro.c, "semantic
// tokens, full answer"), so below this it takes under a millisecond, about
// what a job's round trip through a worker and the loop costs in latency.
#define LANGUAGE_SERVERS_TOKENS_JOB_MIN 4096

// A question about the code lenses of a buffer's document, or about the
// command of one of them (codeLens/resolve), not yet answered.
typedef struct LensQuestion {
    Editor *ed;             // NULL while the slot is free
    LanguageServer *server; // the one asked
    i32 buffer;             // the id of the buffer asked about
    i64 version;            // the version of the text the server had when asked
    u32 lens;               // the id of the lens asked about (CodeLens.id); 0 for all of them
    bool run;               // the lens is to be run once it has its command
} LensQuestion;

// Questions of this kind that may wait at once, over all documents: the
// lenses of each shown, and the commands of those on screen.
#define LANGUAGE_SERVERS_LENSES_MAX 16

// How long the text must be left alone before a server is asked for the code
// lenses of a document, once opened, changed or shown.
#define LANGUAGE_SERVERS_LENS_DELAY_MS 250

// A question about the inlay hints of some lines of a buffer's document.
typedef struct HintsQuestion {
    Editor *ed;             // NULL while the question is not there
    LanguageServer *server; // the one asked
    i32 buffer;             // the id of the buffer asked about
    u64 changes;            // its document's `changes` then
    isize first_line;       // the lines asked about: [first_line, end_line)
    isize end_line;
} HintsQuestion;

// How long the text and the view must be left alone before inlay hints are
// asked for. A question takes in the lines on screen and as many again
// above and below them.
#define LANGUAGE_SERVERS_HINTS_DELAY_MS 100

// A question about what is wrong with one buffer's document, not yet answered.
typedef struct PullQuestion {
    Editor *ed;             // NULL while the slot is free
    LanguageServer *server; // the one asked
    i32 buffer;             // the id of the buffer asked about
    i64 version;            // the version of the text the server had when asked
} PullQuestion;

// Questions of this kind that may wait at once, over all servers and documents.
#define LANGUAGE_SERVERS_PULLS_MAX 16

// How long the text must be left alone before a server is asked what is wrong
// with it, once opened or changed.
#define LANGUAGE_SERVERS_PULL_DELAY_MS 100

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
    LanguageServer *server; // the one asked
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
    // The programs said not to be installed, so that it is said once and not
    // for every file or project: views into the languages' arena. A program
    // past the room there is for them is said again.
    Str missing_said[LANGUAGE_SERVERS_MAX];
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
    isize place_cap;
    // The picker of every diagnostic while it is open: the function it was
    // opened with to choose an item, which tells it from other pickers; NULL
    // when it is not open. Its items of files not open are `places`.
    PickerAcceptFn diagnostics_picker;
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
    // The selections being formatted, as `format_ranges` of the document
    // `format_uri`, asked of `format_server` in groups as slots of
    // `questions` come free: `format_next` of them have been asked, each
    // question with the sequence `format_sequence` (0: none is, or they have
    // been given up on) and the fields of `format_question`; `format_waiting`
    // of them, asked or not, not yet answered, and the edits of those that
    // have been, in `format_arena`, to make together once all are.
    u64 format_sequence;
    isize format_waiting;
    LanguageServer *format_server;
    ServerQuestion format_question;
    Str format_uri;
    LspRange *format_ranges;
    isize format_count;
    isize format_next;
    i32 format_tab_size;
    bool format_spaces;
    Arena format_arena; // reserved when first needed
    ARRAY_OF(LspEdit) format_edits;
    ServerCodeActions code_actions;
    // Inlay hints (the `inlay-hints` setting), for the document of the window
    // being edited: the question waiting for its answer, if any, which a
    // newer one calls off; and the question to ask when `hints_timer` fires,
    // which waits for the text and the view to be left alone.
    HintsQuestion hints;
    HintsQuestion hints_due;
    LoopTimer *hints_timer;
    // Pull diagnostics: the questions waiting, and the timer that asks the
    // documents that are due once the text is left alone; `pull_stamp` is
    // what was due when it was last started (0: nothing).
    PullQuestion pulls[LANGUAGE_SERVERS_PULLS_MAX];
    LoopTimer *pull_timer;
    u64 pull_stamp;
    // Semantic tokens (the `semantic-tokens` setting), as pull diagnostics:
    // the questions waiting, and the timer that asks those that are due once
    // the text is left alone.
    TokensQuestion tokens[LANGUAGE_SERVERS_TOKENS_MAX];
    LoopTimer *tokens_timer;
    u64 tokens_stamp;
    // The records of answers being decoded on workers, in the editor's `perm`:
    // a record outlives the buffer it is for, and `decodes_running` counts
    // those whose job has not ended, which language_servers_destroy waits for.
    Pool decodes;
    bool decodes_ready;
    isize decodes_running;
    // Code lenses (the `code-lens` setting), as semantic tokens: the questions
    // waiting, about documents and about the commands of lenses on screen, and
    // the timer that asks for the lenses of those that are due.
    LensQuestion lenses[LANGUAGE_SERVERS_LENSES_MAX];
    LoopTimer *lens_timer;
    u64 lens_stamp;
    // Whether the call hierarchy asked last is of incoming calls.
    bool calls_incoming;
} LanguageServers;

// Starts what needs starting, opens what needs opening, and tells each
// server of the changes made since it was last told. With the `inlay-hints`
// setting, has the inlay hints of the lines around those the window being
// edited shows asked for, once the text and the view have been left alone
// for LANGUAGE_SERVERS_HINTS_DELAY_MS, if the document has changed since its
// hints were given or those lines were not among the lines they were for;
// an answer about text that has changed since it was asked is dropped.
// Each server that offers it (pull diagnostics) is asked what is wrong with each
// document it has open, on its own, LANGUAGE_SERVERS_PULL_DELAY_MS after the
// document was opened or last changed, or when the server says to ask again; its
// answer replaces only what it said before.
// Without the setting, every document's hints are dropped. With the
// `semantic-tokens` setting, the first server of each document a window shows
// that gives semantic tokens is asked for them
// LANGUAGE_SERVERS_TOKENS_DELAY_MS after the document was opened, last
// changed or shown, or the theme changed, or when the server says to ask
// again: as changes to its last answer, if it can. The answer replaces the
// document's tokens, each drawn in the theme's style of what its type is
// called (a "parameter" as "variable.parameter"), ".builtin" after it for one
// the server marks "defaultLibrary"; an answer about a text that has changed
// since is kept to be changed by the next, but not drawn. An answer of
// LANGUAGE_SERVERS_TOKENS_JOB_MIN tokens or more is decoded on a worker, and
// dropped when done if another has come since or the text the server knew has
// changed. Without the setting, every document's tokens are dropped. With the
// `code-lens` setting, the first server of each document a window shows that
// gives code lenses is asked for them LANGUAGE_SERVERS_LENS_DELAY_MS after
// the document was opened, last changed or shown, or when the server says to
// ask again; the answer replaces the document's lenses, and an answer about a
// text that has changed since is dropped. The command of a lens on screen in any window that the server
// left out is asked for (codeLens/resolve), once. Without the setting, every
// document's lenses are dropped. Called before every frame, after the views
// are scrolled; cheap when there is nothing to do.
void language_servers_sync(Editor *ed);

// The theme has changed: every document's semantic tokens are dropped, to be
// asked for again and drawn in its styles.
void language_servers_theme_changed(Editor *ed);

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

// The three below act on the servers of the document being edited whose
// program is called `name` (its file name, "clangd"), or on all of them if
// `name` is empty, and say in the message line if there is none.
//
// Stops each, and starts it again; one that could not be started is tried
// again, and one that could not be given a place is looked for one. Says how
// it went in the message line.
MUST_CHECK Status language_servers_restart(Editor *ed, Str name);
// Stops each, politely.
MUST_CHECK Status language_servers_stop(Editor *ed, Str name);
// Has the first server of the document that lists the command named at the
// start of `argument` run it (workspace/executeCommand), with the JSON array
// that follows its name, if any, as its arguments. With no argument, offers
// the commands the servers list in a picker.
MUST_CHECK Status language_servers_workspace_command(Editor *ed, Str argument);
// Shows what each has logged and written to its error stream, the last 64 KB
// of it, in a new read-only scratch buffer, which counts as saved, with the
// cursor at the end; with several, each under a line with its name. Says in
// the message line if none has logged anything.
MUST_CHECK Status language_servers_log(Editor *ed, Str name);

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

// Whether a question about the document being edited would be put to a
// server now: one of its servers is ready, has the document open, and can
// find places of `kind` (language_servers_goto), or say where the thing under
// the cursor is named (language_servers_highlight). Says nothing: for falling
// back to what the syntax tree knows where no server can answer.
bool language_servers_can_locate(const Editor *ed, LspLocationKind kind);
bool language_servers_can_highlight(const Editor *ed);

// Goes to the place the diagnostic under the cursor has related information
// about, straight there if it is one, or through a picker of them if several.
// Says in the message line if there are none.
MUST_CHECK Status language_servers_related(const CommandContext *cc);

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
MUST_CHECK Status language_servers_format_selections(const CommandContext *cc);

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
MUST_CHECK Status language_servers_rename_symbol(const CommandContext *cc);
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
MUST_CHECK Status language_servers_hover(const CommandContext *cc);

// The `symbol_picker` command: asks the server for the symbols of the
// document being edited, and offers them in a picker, each as its kind, its
// name (with what holds it) and its line; choosing one goes to it, as a jump,
// and the preview shows it. The answer is dropped as for language_servers_goto's;
// a server that answers none says so in the message line.
MUST_CHECK Status language_servers_document_symbols(const CommandContext *cc);

// The `workspace_symbol_picker` command: opens a picker of the symbols of
// the project the server of the document being edited knows. What is typed
// in it is asked of the server again each time it changes (the question
// before is called off), and the answer takes the place of the list; what is
// in the list is still matched against what is typed. An answer is dropped if
// another question has been asked since, or the picker is closed. Choosing a
// symbol opens its file there.
MUST_CHECK Status language_servers_workspace_symbols(const CommandContext *cc);
// For the picker of every diagnostic, being made with `accept` to choose an
// item (workspace_diagnostics_picker): adds what each server has said is wrong
// with files that are not open in it, each item "path:line:column severity
// message", the column as the server counts, with data below 0; and asks each
// server that is ready and offers it what is wrong across its project (pull
// diagnostics), calling off what was asked for such a picker before.
// `*out_asked` is whether any was asked, when the picker is to open even with
// nothing in it yet. Each answer is kept as a server's own reports on files
// not open are, and while the picker is open adds the files that were not
// kept before; an answer that is an error, or that does not come, changes
// nothing.
MUST_CHECK Status language_servers_list_closed(Editor *ed, PickerAcceptFn accept,
                                               bool *out_asked);
// Of an item added so (data below 0): goes to its place, reading the file if
// it is not open, and turning the server's place into one in its text only
// then; and says where it leads, for the preview.
MUST_CHECK Status language_servers_go_to_closed(Editor *ed, const PickerItem *item);
MUST_CHECK Status language_servers_closed_place(Editor *ed, const PickerItem *item,
                                                PickerPlace *out);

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
MUST_CHECK Status language_servers_signature_help(const CommandContext *cc);
// The `completion` command, in insert mode: asks the server what the word
// being typed at the primary cursor could be completed with, and offers its
// answer in the menu (editor/menu.h), sorted as the server says. Accepting an
// item puts it in place of the word at every cursor, with the edits elsewhere
// that go with it made once, as part of the undo step of the typing; a
// snippet's tab stops are then moved through (editor/snippet_session.h). The
// answer is dropped if another
// question has been asked, insert mode or the window has been left, or more
// than that word has been typed on.
MUST_CHECK Status language_servers_complete(const CommandContext *cc);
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
MUST_CHECK Status language_servers_code_actions(const CommandContext *cc);

// The `incoming_calls` and `outgoing_calls` commands: asks the server what
// function or method the cursor is in (the first it names, if several), then
// what calls it, with `incoming`, or what it calls, and offers the answer in a
// picker of four columns: the kind, the name, its detail (a signature), and
// "path:line". An incoming call is an item for each place it is made, which
// choosing goes to; an outgoing one an item for each function called, which
// choosing goes to the name of. Dropped as language_servers_goto's answer is,
// either answer. Says in the message line why not, if it cannot ask, and if
// there is nothing at the cursor or no call.
MUST_CHECK Status language_servers_calls(Editor *ed, bool incoming);

// The `code_lens` command: runs the code lens on the line of the primary
// cursor (workspace/executeCommand, through the server that gave it), its
// command asked for first if the server left it out; with several there, offers
// them as language_servers_code_lens_picker does. Says in the message line if
// there is none, or why it cannot be run.
MUST_CHECK Status language_servers_code_lens(const CommandContext *cc);
// The `code_lens_picker` command: offers the code lenses of the document being
// edited in a picker of two columns, the line and the title; the preview shows
// the line, and choosing one runs it as language_servers_code_lens does.
MUST_CHECK Status language_servers_code_lens_picker(const CommandContext *cc);

// For the status line: the name of the first server of `b`'s document that
// is not ready, and how it is doing ("clangd: starting"), or else of the
// first that says it is at work, and that work ("clangd: indexing 42%");
// empty if none of them has anything to say, which is the usual case and not
// worth the room.
Str language_servers_status(Editor *ed, const Buffer *b);

// The file: URI for `b`'s document, allocated in `a`, or CX_ERR_NOT_FOUND if
// the buffer has no file path. `*out_uri` is empty on failure.
MUST_CHECK Status language_servers_buffer_uri(Arena *a, const Editor *ed, const Buffer *b,
                                              Str *out_uri);

// Sends an arbitrary JSON-RPC request `method` with `params_json` (valid JSON
// text, or empty to omit "params") to the first ready server attached to `b`
// (matching `server_name_opt` if non-empty). Returns CX_ERR_NOT_FOUND if no
// matching ready server has `b` open.
MUST_CHECK Status language_servers_request(Editor *ed, Buffer *b, Str server_name_opt, Str method,
                                           Str params_json, u64 timeout_ms, LspRawFn cb,
                                           void *user);

#endif
