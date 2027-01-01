// Editor: the whole editing session as one struct, and the three things
// that can happen to it: a key arrives, the screen changes size, a frame is
// wanted.
//
// It has no idea where keys come from or where frames go. The application
// feeds it from the terminal; tests feed it from strings and read the grid.
#ifndef CELIX_EDITOR_EDITOR_H
#define CELIX_EDITOR_EDITOR_H

#include "base/base.h"
#include "core/grid.h"
#include "core/jump_label.h"
#include "core/key.h"
#include "core/layout.h"
#include "core/line_edit.h"
#include "core/line_history.h"
#include "core/log.h"
#include "core/regex.h"
#include "core/rope.h"
#include "core/strbuf.h"
#include "core/text.h"
#include "editor/auto_save.h"
#include "editor/disk_watch.h"
#include "editor/document.h"
#include "editor/explorer.h"
#include "editor/file_picker.h"
#include "editor/global_search.h"
#include "editor/grammar_install.h"
#include "editor/health.h"
#include "editor/jumps.h"
#include "editor/keymap.h"
#include "editor/language_servers.h"
#include "editor/languages_file.h"
#include "editor/marks.h"
#include "editor/menu.h"
#include "editor/oil.h"
#include "editor/panel.h"
#include "editor/picker.h"
#include "editor/popup.h"
#include "editor/preview.h"
#include "editor/recent_files.h"
#include "editor/registers.h"
#include "editor/segments.h"
#include "editor/shell.h"
#include "editor/snippet_session.h"
#include "editor/theme.h"
#include "editor/topline.h"
#include "editor/vcs.h"
#include "editor/view.h"
#include "editor/which_key.h"
#include "mem/arena.h"
#include "mem/pool.h"
#include "platform/clipboard.h"
#include "platform/file.h"
#include "platform/loop.h"
#include "syntax/language.h"
#include "term/encode.h"

typedef struct EditorHealthJob EditorHealthJob;

typedef enum Mode {
    MODE_NORMAL,
    MODE_INSERT,
    MODE_SELECT, // like normal, but movement extends the selection
    MODE_PROMPT, // typing on the command line
    MODE_PICKER, // choosing from a list
    MODE_COUNT
} Mode;

const char *mode_name(Mode mode);

// The keymaps that are not a mode's, for a part of the screen or a piece of
// work that takes keys of its own while it is up, after the modes' in
// Editor.keymaps. Named in the configuration as the modes are: [keys.popup],
// [keys.shell], [keys.menu], [keys.snippet], [keys.dialog], [keys.explorer],
// [keys.oil].
enum {
    KEYMAP_POPUP = MODE_COUNT, // while a popup is shown (editor/popup.h)
    KEYMAP_SHELL,              // while shell commands run (editor/shell.h)
    KEYMAP_MENU,               // while a menu is shown (editor/menu.h)
    KEYMAP_SNIPPET,            // while a snippet is filled in (editor/snippet_session.h)
    KEYMAP_DIALOG,             // while a question is asked (editor/popup.h), the only one
    KEYMAP_EXPLORER,           // while the file explorer has the focus (editor/explorer.h)
    KEYMAP_OIL,                // while an oil directory buffer is focused (editor/oil.h)
    KEYMAP_COUNT
};

typedef struct Editor Editor;
typedef struct InputEvent InputEvent;
typedef struct CommandContext CommandContext;

// See `wake` below.
typedef void (*EditorWakeFn)(void *user);

// A command that needs one more key as its argument (the character to find,
// the character to replace with) sets one of these; the next key pressed
// goes to it instead of to the keymap, with a context made then
// (editor/command.h), whose count and register are the command's.
typedef Status (*NextKeyFn)(const CommandContext *cc, Key key);

#define EDITOR_PROMPT_MAX 512

// How a message is shown, and how it ranks: a later message does not
// replace one of a higher level that is still on the screen.
typedef enum MessageLevel {
    MESSAGE_INFO,
    MESSAGE_WARNING,
    MESSAGE_ERROR
} MessageLevel;

// The longest message, with its end; a longer one is cut and ends in "…".
#define EDITOR_MESSAGE_MAX 240
#define EDITOR_MESSAGES_KEPT 64

typedef struct EditorMessage {
    MessageLevel level;
    char text[EDITOR_MESSAGE_MAX];
} EditorMessage;

// Notifications: messages for what arrives while the user is about something
// else (editor_notify), shown one row each against the top right of the
// windows, the newest on top, for `notification-timeout` milliseconds. They
// take no keys. The most shown at once; a new one puts out the oldest.
#define EDITOR_NOTIFICATIONS_MAX 4

typedef struct EditorNotification {
    EditorMessage message;
    // On the loop's clock, when it goes; 0 until there is a loop, whose
    // arrival (editor_attach_loop, after the first frame) starts the time.
    u64 until_ms;
} EditorNotification;

// What the command line is being used for: what its text means when it is
// accepted. All but the first take a regular expression (editor/search.h).
typedef enum PromptKind {
    PROMPT_COMMAND,         // a typed command, after ":"
    PROMPT_SEARCH,          // search forward
    PROMPT_SEARCH_BACKWARD, // search backward
    PROMPT_SELECT,          // select the matches inside the selection
    PROMPT_SPLIT,           // split the selection at the matches
    PROMPT_KEEP,            // keep the ranges that contain a match
    PROMPT_REMOVE,          // drop the ranges that contain a match
    PROMPT_GLOBAL_SEARCH,   // a pattern to look for in every file of the project
    PROMPT_GLOBAL_SEARCH_HERE, // the same, in the files below the current directory
    PROMPT_RENAME,             // a new name for the thing under the cursor (language server)
    // A command line for the shell (editor/shell.h), by what is done with it.
    PROMPT_SHELL_PIPE,          // SHELL_REPLACE
    PROMPT_SHELL_PIPE_TO,       // SHELL_IGNORE
    PROMPT_SHELL_INSERT_OUTPUT, // SHELL_INSERT
    PROMPT_SHELL_APPEND_OUTPUT, // SHELL_APPEND
    PROMPT_SHELL_KEEP,          // SHELL_KEEP
    PROMPT_PLUGIN               // opened by a plugin (cx.ui.prompt)
} PromptKind;

// True for the kinds whose line is a pattern applied to the document, and
// shown at work as it is typed (search.h).
static inline bool prompt_kind_previews(PromptKind kind) {
    return kind == PROMPT_SEARCH || kind == PROMPT_SEARCH_BACKWARD || kind == PROMPT_SELECT ||
           kind == PROMPT_SPLIT || kind == PROMPT_KEEP || kind == PROMPT_REMOVE;
}

// The lines entered on the command line are kept for recalling in three
// histories: typed commands, shell command lines, and patterns, which every
// other kind shares.
typedef enum PromptHistory {
    PROMPT_HISTORY_COMMANDS,
    PROMPT_HISTORY_PATTERNS,
    PROMPT_HISTORY_SHELL,
    PROMPT_HISTORY_PLUGINS,
    PROMPT_HISTORY_COUNT
} PromptHistory;

static inline PromptHistory prompt_kind_history(PromptKind kind) {
    if (kind == PROMPT_COMMAND) return PROMPT_HISTORY_COMMANDS;
    if (kind == PROMPT_PLUGIN) return PROMPT_HISTORY_PLUGINS;
    return kind >= PROMPT_SHELL_PIPE ? PROMPT_HISTORY_SHELL : PROMPT_HISTORY_PATTERNS;
}

// The text each history keeps, at most; the oldest lines go to make room.
#define EDITOR_HISTORY_BYTES KB(16)
// What the log keeps between writes to its file; enough for every line of
// the time before the first frame, and of a busy frame.
#define EDITOR_LOG_BYTES KB(64)

// What a key runs when it is bound, in the configuration, to more than one
// plain command, or to a macro: a list of steps, each a command, a typed
// command line, or keys to be pressed.
#define ACTION_TYPED (-1)
#define ACTION_KEYS (-2)

typedef struct ActionStep {
    i32 command;      // an index into the command table, or ACTION_TYPED or ACTION_KEYS
    Str typed;        // ACTION_TYPED: the line, without its ":"
    const Key *keys;  // ACTION_KEYS: the keys, pressed once the rest of the key's work is done
    isize key_count;
} ActionStep;

typedef struct Action {
    ActionStep *steps;
    isize count;
} Action;

// What a keymap holds for an action, where it holds a command's id for a
// command: ACTION_ID_FIRST for the first of Editor.actions, one less for each
// after it. Every command's id is 0 or more.
#define ACTION_ID_FIRST (-2)

// A command registered at run time (editor/command.h): what it is called,
// its line of documentation, and the function with what it is called with.
typedef Status (*CommandUserFn)(const CommandContext *cc, void *user);

typedef struct RegisteredCommand {
    const char *name;
    const char *doc;  // "" while `fn` is NULL
    CommandUserFn fn; // NULL once the command is removed
    void *user;
    isize builtin;    // the built-in command of the same name, whose place it takes; -1 if none
} RegisteredCommand;

// The commands registered at run time. One whose name is new is in `added`,
// and keeps its place there, and so its id, for good: removing it leaves the
// place, for a command registered under the name again. One that takes the
// place of a built-in command is in `replaced`, in no order, and is known by
// the built-in's id.
typedef struct CommandRegistry {
    struct {
        RegisteredCommand *items;
        isize len;
        isize cap;
    } added;
    struct {
        RegisteredCommand *items;
        isize len;
        isize cap;
    } replaced;
} CommandRegistry;

// Events: what happened to the buffers, kept in order for a layer above to
// act on after the key (plugins: plugin/plugins.h). Nothing is kept until
// someone listens (editor_listen). The editor raises the first four; the
// mode is the listener's to watch, as it changes in too many places to raise.
typedef enum EditorEventKind {
    EDITOR_EVENT_BUFFER_OPENED,      // a buffer was made: a file opened, a new or a hidden one
    EDITOR_EVENT_BUFFER_SAVED,       // its text was written to its file
    EDITOR_EVENT_BUFFER_CLOSED,      // it is gone: `buffer` names no buffer any more
    EDITOR_EVENT_FILE_TYPE,          // its document's language became known, or changed
    EDITOR_EVENT_MODE_CHANGED,       // the mode changed: `mode` now, `from` before
    EDITOR_EVENT_BUFFER_CHANGED,     // text changed since last look: [range_from, range_to)
    EDITOR_EVENT_SELECTION_CHANGED,  // focused buffer's selection or active buffer changed
    EDITOR_EVENT_FOCUS_GAINED,       // terminal gained focus
    EDITOR_EVENT_FOCUS_LOST,         // terminal lost focus
    EDITOR_EVENT_LSP_ATTACHED,       // a language server opened the buffer: `detail` is its name
    EDITOR_EVENT_DIAGNOSTICS_CHANGED,// diagnostics for an open buffer were updated
    EDITOR_EVENT_BEFORE_QUIT,        // the editor is about to quit
    EDITOR_EVENT_KIND_COUNT
} EditorEventKind;

typedef struct EditorEvent {
    EditorEventKind kind;
    i32 buffer;      // the buffer's id; 0 for mode/focus/quit events
    Mode mode;       // EDITOR_EVENT_MODE_CHANGED: the mode now, and the one before
    Mode from;
    isize range_from;// EDITOR_EVENT_BUFFER_CHANGED: earliest touched byte in current text
    isize range_to;  // EDITOR_EVENT_BUFFER_CHANGED: end byte of touched span in current text
    char detail[64]; // EDITOR_EVENT_LSP_ATTACHED: NUL-terminated server name
} EditorEvent;

// The most events kept between two looks; past it the newest are lost, and
// counted.
#define EDITOR_EVENTS_MAX 256

typedef struct EditorEvents {
    EditorEvent items[EDITOR_EVENTS_MAX]; // a ring: `len` of them from `first`
    i32 first;
    i32 len;
    isize lost;
    bool on;
} EditorEvents;

// A key sequence the user bound, by the keymap it is in (a Mode, or one of
// the KEYMAP_ values).
typedef struct UserBinding {
    i32 mode;
    isize depth;
    Key keys[KEYMAP_MAX_SEQUENCE];
} UserBinding;

// What was found, and what was wrong, in the configuration file.
typedef struct ConfigProblem {
    i32 line; // 1-based; 0 if the problem is not tied to a line
    Str text;
    Str file; // the theme file or the workspace's file it is in; empty for the configuration file
    i32 awaits; // one more than the place in Editor.awaited of the binding it is about; 0 if none
} ConfigProblem;

// A binding of the configuration file that names a command there is none
// of, kept to be made if every command it names is registered later
// (editor/config.h).
typedef struct AwaitedBinding {
    UserBinding keys;
    const char *keymap; // the keymap's name in the file
    Str *steps;         // what the binding runs, each step as it is written
    isize count;        // 0 once the binding is made
    Str description;    // its "+desc"; empty if it has none
} AwaitedBinding;

#define CONFIG_PROBLEMS_KEPT 64

typedef struct ConfigReport {
    Str path;    // the file looked for; empty if none could be worked out
    Str reading; // the theme file being read, while one is: see ConfigProblem
    Str workspace;      // the workspace's file, if one was read; empty otherwise
    bool in_workspace;  // the workspace's file is being applied, which is not trusted
    bool found;  // it existed and was read
    ConfigProblem *items;
    isize len;
    isize cap;
    isize total; // may exceed `len`: only the first CONFIG_PROBLEMS_KEPT are kept
} ConfigReport;

// A run of keys, kept so that it can be pressed again. Its arena is
// reserved the first time a key goes in.
typedef struct KeyTape {
    Arena arena;
    Key *items;
    isize len;
    isize cap;
} KeyTape;

// A buffer: a document that is open, and where it was last looked at.
typedef struct Buffer {
    Document doc;
    View view; // the view of the window that last left it (editor_show_buffer)
    i32 id;    // 1, 2, 3... in the order opened; not reused within a session
    BufferServer server;
    isize history_drops_told; // the document's `history_drops` the user has been told of
    u64 changes_seen;         // the document's `changes` when edited_at was last worked out
    u64 edited_at;            // Editor.edit_clock when its text last changed; 0 if never
    DiskWatchDir *disk_dir;   // the watched directory its file is in, or NULL (editor/disk_watch)
    AutoSaveState auto_save;  // what editor/auto_save has seen of it
    OilBuffer oil;            // editable directory buffer state (editor/oil.h)
} Buffer;

// A window: a part of the screen showing a buffer, with its own view of it,
// its own record of jumps, and its own selection of the buffer's text.
// Of the windows showing one buffer, at most one has the document's own
// selection (`Document.selection`) as its selection, and the window being
// edited always does; each of the others has its selection parked in
// `selection` (document_park_selection), so that every change carries it
// along. A window is parked only when another window takes the document's
// selection, and takes it back when it is edited again.
typedef struct Window {
    Buffer *buffer;
    Buffer *last_buffer; // the one it showed before this one, if it is still open
    View view;
    Jumps jumps; // places to go back to, across all buffers
    DocumentSelection selection;
    bool parked; // its selection is in `selection`, not the document's own
    i32 node;    // its node in the editor's layout, for as long as it is open
    // 1, 2, 3... in the order opened; not reused within a session, so that
    // work that outlives a window (a question to a language server) can tell
    // that it has gone.
    i32 id;
} Window;

#define EDITOR_BUFFERS_MAX 1024

// When the row of open buffers' names is shown at the top of the screen.
typedef enum EditorBufferline {
    EDITOR_BUFFERLINE_MULTIPLE, // while more than one buffer is open
    EDITOR_BUFFERLINE_ALWAYS,
    EDITOR_BUFFERLINE_NEVER
} EditorBufferline;

// The most keys kept of the command being typed: a key sequence, and the
// count and register keys given before it.
#define EDITOR_RECENT_MAX (KEYMAP_MAX_SEQUENCE + 24)

// How many macros may be replaying one inside another.
#define EDITOR_REPLAY_DEPTH_MAX 8

// The longest paste taken in.
#define EDITOR_PASTE_MAX MB(64)
// The most text sent to the terminal's clipboard in one yank: terminals
// refuse sequences much past 100 KB, and this is 100 KB once encoded.
#define EDITOR_TERMINAL_CLIPBOARD_MAX KB(72)

// The most spaces the `indent` setting can make one level of indentation.
#define EDITOR_INDENT_MAX 16

// The most columns the `rulers` setting can mark.
#define EDITOR_RULERS_MAX 8

// What the status line can show, each a segment named in the settings
// `statusline-left`, `statusline-center` and `statusline-right`: the mode;
// the macro being recorded; the file's path, which gives way when the row
// is short; "[+]" for unsaved changes; "[!]" or "[gone]" for a file changed
// or removed on disk; the buffer's place among several; "loading N%" while a
// large file is read, "[partial]" if it could not be read whole, and
// "parsing..." while one is parsed; what its language server is doing; the branch, left
// out when it would leave the path too little room; the count and keys of a
// command being typed; the register chosen; the counts of diagnostics; the
// number of selections, when more than one; the language; the file's
// encoding, when it is not UTF-8; "CRLF"; "BOM";
// the cursor's line and column, and the line count. A segment with nothing
// to say is left out with its gap. EDITOR_STATUS_CUSTOM and every number
// above it is a segment set by code, named in the same settings: the one in
// slot (number - EDITOR_STATUS_CUSTOM) of editor/segments.h.
typedef enum EditorStatusSegment {
    EDITOR_STATUS_MODE,
    EDITOR_STATUS_RECORDING,
    EDITOR_STATUS_FILE_NAME,
    EDITOR_STATUS_MODIFIED,
    EDITOR_STATUS_DISK_STATE,
    EDITOR_STATUS_BUFFER_INDEX,
    EDITOR_STATUS_PARSING,
    EDITOR_STATUS_LANGUAGE_SERVER,
    EDITOR_STATUS_VERSION_CONTROL,
    EDITOR_STATUS_PENDING_KEYS,
    EDITOR_STATUS_REGISTER,
    EDITOR_STATUS_DIAGNOSTICS,
    EDITOR_STATUS_SELECTIONS,
    EDITOR_STATUS_FILE_TYPE,
    EDITOR_STATUS_ENCODING,
    EDITOR_STATUS_LINE_ENDING,
    EDITOR_STATUS_BOM,
    EDITOR_STATUS_POSITION
} EditorStatusSegment;

#define EDITOR_STATUS_CUSTOM (EDITOR_STATUS_POSITION + 1)

// The most segments one part of the status line can list.
#define EDITOR_STATUS_SEGMENTS_MAX 16

// The segments of one part of the status line, in the order shown.
typedef struct EditorStatusList {
    EditorStatusSegment items[EDITOR_STATUS_SEGMENTS_MAX];
    i32 count;
} EditorStatusList;

// The longest the `escape-delay` setting can make the Escape key wait.
#define EDITOR_ESCAPE_DELAY_MAX_MS 2000

// The last pattern searched for, compiled once for showing its matches on
// every frame (search_shown_pattern). `source` is the text it was compiled
// from, in `arena`, which is reserved the first time; `regex` is all zero
// if that text is not a valid pattern.
typedef struct SearchShown {
    Arena arena;
    Str source;
    Regex regex;
    bool compiled;
} SearchShown;

// What the search typed on the command line last found (editor/search.c):
// `pattern`, and where its match began, or -1 if there was none, in the text
// of `doc` at its change `changes`. A literal pattern that extends it cannot
// match before there, so the next key's search starts there. Empty (`len`
// 0) when the line opens.
typedef struct SearchTyped {
    const Document *doc;
    u64 changes;
    isize found_at;
    isize len;
    u8 pattern[EDITOR_PROMPT_MAX];
} SearchTyped;

// What one search typed on the command line was asked: two that ask the same
// find the same, from where the line was opened.
typedef struct SearchAsk {
    PromptKind kind;
    const Document *doc;
    u64 changes;
    bool wrap, smart_case;
    isize len;
    u8 pattern[EDITOR_PROMPT_MAX];
} SearchAsk;

// The search typed on the command line over a text too long to search
// between two keys (editor/search.c): it runs on a worker, and what it finds
// is shown when it lands. `job` is the one running for the line as it stands,
// if any; a key that changes the line abandons it. `running` counts those
// started whose end has not come back, abandoned or not. While `landed`, the
// last to come back asked `ask` and found `match` (if `found`; `wrapped` if
// round the end of the text) or was given up on (`st` CX_ERR_BUSY).
typedef struct SearchJob SearchJob;
typedef struct SearchBackground {
    SearchJob *job;
    isize running;
    bool landed, found, wrapped;
    Status st;
    Range match;
    SearchAsk ask;
} SearchBackground;

struct Editor {
    Arena *perm;    // lives as long as the editor
    Arena *scratch; // reset before every key and every frame

    Arena rope_arena;
    RopePool ropes;

    // The open buffers, in the order they were opened. There is always at
    // least one, and one of them is being edited: `buffer`, the one shown
    // in `window`, the window being edited. `doc` is its document and `view`
    // the window's view, so that code can say `ed->doc` (a command finds
    // them in its context, editor/command.h); only
    // editor_show_buffer and the functions for windows below change
    // `window`, `buffer`, `doc` and `view`.
    Pool buffer_pool;
    Buffer *buffers[EDITOR_BUFFERS_MAX];
    isize buffer_count;
    // The windows, how the screen is shared among them, and each by its
    // node in the layout (NULL at the nodes that are not windows). There is
    // always at least one, from editor_init on.
    Pool window_pool;
    Layout layout;
    Window *windows[LAYOUT_NODES_MAX];
    Window *window;
    Buffer *buffer;
    Document *doc;
    View *view;
    i32 next_buffer_id;
    i32 next_window_id;
    i32 decoration_namespaces; // how many editor_decoration_namespace has handed out
    // The languages there are. Grammars load on first use, and only once
    // there is a runtime directory to load them from.
    Languages languages;
    LanguagesFileReport languages_report; // what was wrong with languages.toml, if anything

    Theme theme;
    Str theme_name; // the theme chosen by name; in config_arena, or a literal
    bool theme_chosen;   // the configuration or :theme chose or styled a theme
    bool terminal_light; // the terminal reported a light background
    bool legacy_keys;    // the terminal is known not to have the kitty keyboard protocol
    i32 tab_width;
    // The terminal draws East Asian ambiguous characters two columns wide:
    // every width the editor works out, of text and of what is drawn, counts
    // them so (TextColumns, Grid.ambiguous_wide).
    bool ambiguous_wide;
    // One level of indentation: 0 for a tab, else that many spaces. A
    // document whose file shows one of its own uses that instead.
    i32 indent;
    bool true_color;          // 24-bit colour whatever the environment says
    // The mouse acts on the editor (editor_handle_mouse). The application
    // also reads it once, at startup, to decide whether the terminal is told
    // to report the mouse at all.
    bool mouse;
    // A left button press in the text is held, and where it was: a drag
    // selects from there.
    bool mouse_down;
    isize mouse_anchor;
    // How long a lone ESC from the terminal waits for the rest of an escape
    // sequence before it is taken to be the Escape key. Read by the input
    // loop; longer for slow links.
    i32 escape_delay_ms;
    bool auto_pairs;          // brackets and quotes are typed in pairs (core/autopair)
    i32 history_size_mb;      // what the undo history of a document opened from now on may take up
    // Undo logs (editor/undo_log): the `undo-file` setting, for files opened
    // from now on; where the logs are kept, empty for nowhere (only the
    // application points it at the state directory, with undo_log_keep);
    // and whether a log was written this session.
    bool undo_file;
    Str undo_dir;
    bool undo_logs_written;
    i32 scrolloff;           // lines kept between the cursor and the view's edges
    // Seconds a language server has to answer, for a language that does not
    // say (Language.server_timeout_s). Read when a server is started.
    i32 language_server_timeout_s;
    EditorBufferline bufferline;
    // The shape of the terminal's cursor in normal, insert and select mode,
    // by Mode. Block means no terminal cursor: the character is drawn in the
    // theme's cursor style instead.
    CursorShape cursor_shapes[MODE_SELECT + 1];
    bool cursorline;   // the primary cursor's line is drawn in ui.cursorline
    bool cursorcolumn; // and its column in ui.cursorcolumn
    // Text columns, counting from 1, drawn in ui.virtual.ruler.
    i32 rulers[EDITOR_RULERS_MAX];
    i32 ruler_count;
    // What every window's gutter is made of (View.gutters), and what it
    // numbers lines by (`line-number`).
    ViewGutters gutters;
    // The status line's segments: from the left edge, in the middle, and
    // against the right edge.
    EditorStatusList status_left;
    EditorStatusList status_center;
    EditorStatusList status_right;
    Segments segments; // the segments set by code, and their names in the three lists above
    Topline topline;   // custom top-line spans set by code (editor/topline.h)
    ViewWhitespace whitespace; // which blanks are drawn in ui.virtual.whitespace
    bool rainbow_brackets;     // brackets drawn by depth, in rainbow.1 and up
    bool indent_guides;       // guides in ui.virtual.indent-guide at each indent stop
    bool soft_wrap;            // long lines go on in the next rows (core/wrap), not off the edge
    bool format_on_save;       // a save has the language server format the document first
    bool inlay_hints;          // language servers' inlay hints are asked for and drawn
    bool semantic_tokens;      // language servers' semantic tokens are asked for and drawn
    bool code_lens;            // language servers' code lenses are asked for and drawn
    // Missing-grammar onboarding prompt (`grammar-prompt`, on by default):
    // when a file's language has no installed grammar, offer to install it.
    // `grammar_prompt_dir` is the state directory holding the saved dismissal
    // from "No (don't ask again)"; empty in tests.
    bool grammar_prompt;
    bool grammar_prompt_configured;
    bool grammar_prompt_checked;
    Str grammar_prompt_dir;
    // How many severities of diagnostics are drawn as text after their line,
    // the most severe first (0 for none): the `inline-diagnostics` setting,
    // which each document is given (Document.inline_diagnostics).
    i32 inline_diagnostics;
    // Files changed on disk (editor/disk_watch). `auto_reload` is the
    // setting of that name. `disk_watch_on` is set once the first frame is
    // out: nothing looks at the disk before. `focus_events_seen` is set by
    // the first focus report, after which the terminal says when to look;
    // until then (and while `disk_unsettled`, a file seen being written)
    // the application polls with disk_watch_poll. Once the loop is attached,
    // `disk_watch` watches the buffers' directories and the focus report
    // and the poll look only at the files no watch covers.
    bool auto_reload;
    bool disk_watch_on;
    bool focus_events_seen;
    bool disk_unsettled;
    DiskWatch disk_watch;
    bool insert_final_newline; // a save adds a final line break where it is missing
    bool trim_trailing_whitespace; // a save takes spaces and tabs off the ends of lines
    bool editorconfig;         // opening a file reads the .editorconfig files above it
    // goto_word and flash: the characters targets are labelled with (the
    // `jump-label-alphabet` setting), the labels drawn over the window being
    // edited while waiting for keys, in ascending order of place, and the
    // first key of goto_word or the live query and targets of flash.
    Str jump_label_alphabet;
    JumpLabel jump_labels[JUMP_LABEL_MAX];
    isize jump_label_count;
    u8 jump_label_first;
#define EDITOR_FLASH_QUERY_MAX 128
    u8 flash_query[EDITOR_FLASH_QUERY_MAX];
    isize flash_query_len;
    isize flash_targets[JUMP_LABEL_ALPHABET_MAX];
    isize flash_nearest;
    Marks marks;          // named places (editor/mark_picker)
    RecentFiles recent;   // files opened, here and in earlier sessions (editor/recent_files)
    // Auto-save (editor/auto_save): the `auto-save-focus-lost` and
    // `auto-save-delay` settings, and the timer that looks at idle buffers
    // while the delay is set and there is a loop.
    bool auto_save_focus_lost;
    i32 auto_save_delay_ms; // 0 for off
    LoopTimer *auto_save_timer;

    // Everything that comes from configuration lives in one arena, so that
    // reloading is: reset it, bind the defaults, apply the file again.
    Arena config_arena;
    ConfigReport config;
    bool config_is_default; // nothing has been applied since the last reset
    bool workspace_config;  // the `workspace-config` setting: read the workspace's file too
    u32 config_resets;      // how often the configuration went back to the defaults, keymaps and all
    // Plugins (plugin/plugins.h, a layer above this one). The settings
    // `plugin-soft-limit` and `plugin-hard-limit`, in milliseconds, 0 for
    // none, and `plugin-memory-limit`, in MiB; and the plugin log's file,
    // set by what starts the plugins and empty while there are none.
    i32 plugin_soft_ms;
    i32 plugin_hard_ms;
    i32 plugin_memory_mb;
    Str plugin_log_path;
    struct {
        Action *items;
        isize len;
        isize cap;
    } actions;
    // The key sequences the user bound, in the configuration or with :bind,
    // that still stand; the defaults are not here. Reset with `actions`.
    struct {
        UserBinding *items;
        isize len;
        isize cap;
    } user_bindings;
    // The bindings of the file that wait for a command. Reset with `actions`.
    struct {
        AwaitedBinding *items;
        isize len;
        isize cap;
    } awaited;
    // The commands registered at run time, which a reload of the
    // configuration leaves alone (editor/command.h).
    CommandRegistry commands;
    EditorEvents events;

    Mode mode;
    Keymap keymaps[KEYMAP_COUNT]; // by Mode, then the others (KEYMAP_POPUP, KEYMAP_MENU)
    i32 key_state;                         // position in the current mode's keymap
    Key pending_keys[KEYMAP_MAX_SEQUENCE]; // keys typed so far in a sequence
    i32 pending_count;
    // A sticky prefix: after a command that a sequence under it ran, the
    // keymap is back at `sticky_state` (with `sticky_keys` as the keys
    // typed), until a key that is not bound under it. `sticky_arm`: the
    // next prefix reached becomes the sticky one (command sticky_prefix).
    i32 sticky_state;
    bool sticky_arm;
    Key sticky_keys[KEYMAP_MAX_SEQUENCE];
    i32 sticky_count;
    u64 edit_clock; // counts the buffers' changes, to tell which was changed last
    isize count;        // number typed before a command, 0 if none (CommandContext.count)
    bool goals_live;    // the ranges' goals were set by the command just run (Range)
    bool vertical_move; // set by a command whose goals are to stay live after it
    NextKeyFn next_key; // set by a command waiting for its argument key

    // The command line.
    u8 prompt_buf[EDITOR_PROMPT_MAX];
    LineEdit prompt;    // over prompt_buf
    Mode prompt_return; // the mode to go back to
    PromptKind prompt_kind;
    u64 prompt_generation; // incremented whenever a prompt opens
    char plugin_prompt_label[64];
    Status (*plugin_prompt_accept)(Editor *ed, Str line, void *user);
    void *plugin_prompt_user;
    // The selection and the view from when a pattern's command line was
    // opened: the starting point for showing its effect while it is typed.
    Arena prompt_arena;
    Selection prompt_selection;
    View prompt_view;
    SearchTyped search_typed;
    SearchBackground search_background;
    // The lines entered before, in buffers from `perm`. While an older line
    // is shown (`prompt_recalled` entries back; 0 while none is), the one
    // that was being typed waits in `prompt_draft`.
    LineHistory prompt_history[PROMPT_HISTORY_COUNT];
    isize prompt_recalled;
    u8 prompt_draft[EDITOR_PROMPT_MAX];
    isize prompt_draft_len;
    // Completion with tab: the candidates for the word that starts at
    // `complete_from`, `complete_typed` being that word as it was typed,
    // and which of them is in the line (-1: none, the word as typed). They
    // are cycled through for as long as the line is `complete_line`, as the
    // last tab left it. All in `complete_arena`, reserved at the first tab.
    Arena complete_arena;
    Str *complete_items;
    isize complete_count;
    isize complete_at;
    isize complete_from;
    Str complete_typed;
    Str complete_line;

    // The picker: one at a time, open while the mode is MODE_PICKER.
    Picker picker;
    Preview preview; // beside the picker, of the item selected

    // The event loop, once there is one: what background work runs on.
    // NULL before the first frame, and in an editor that never gets one
    // (--health, most tests); features that need it then say so.
    Loop *loop;
    // Called when something has changed with no key having been pressed
    // (results arriving): whoever draws the frames draws another.
    EditorWakeFn wake;
    void *wake_user;
    GlobalSearch global_search;
    // Which external tools there are, probed the first time one is needed
    // or once start-up is over (editor_probe_health_soon), and not again.
    Clipboard clipboard;
    Health health;
    bool health_probed;
    EditorHealthJob *health_job;
    FileLoads file_loads; // large files being read in the background
    Vcs vcs;
    FilePicker file_picker;
    LanguageServers language_servers;
    WhichKey which_key; // the hints for a half-typed key sequence
    Popup popup;        // a box of text at the cursor
    Popup signature;    // the signature of the call being typed, above the cursor
    PopupDialog dialog; // a question, in the middle of the screen
    Panel panel;        // the region beside the windows, and its focus
    PanelMargins ext_margins; // docked panels owned by layers above editor/
    Status (*ext_ui_draw)(Editor *ed, Grid *g, LayerFrame *f, void *user);
    bool (*ext_ui_key)(Editor *ed, Key key, void *user);
    void *ext_ui_user;
    Explorer explorer;  // the tree of files the panel shows
    i32 oil_key_state;  // position in KEYMAP_OIL while an oil buffer has focus
    Key oil_pending_keys[KEYMAP_MAX_SEQUENCE];
    i32 oil_pending_count;
    i32 oil_ns;         // decoration namespace for oil directory entries (-1 until allocated)
    Shell shell;       // shell commands running, and the `shell` setting
    Menu menu;          // a list at the cursor, in insert mode
    SnippetSession snippet; // the tab stops of a snippet being filled in
    GrammarInstall grammar_install;
    VcsDiffs vcs_diffs; // the documents' diffs from git's HEAD, and the `diff-gutter` setting
    u32 surround_from; // "m r": the pair being replaced, between its two keys
    Mode picker_return; // the mode to go back to

    // Registers (see the README). `register_name` is the one chosen with
    // `"` for the next command, 0 if none was; `register_fresh` says it was
    // chosen by the key just handled, so that it is not forgotten at once.
    Registers registers;
    u32 register_name;
    bool register_fresh;
    // The latest paste, for command `paste_cycle`: which entry of the yank
    // history it put (-1 if it did not come from one), in which buffer,
    // and the document's `selection_changes` just after. The cycle holds
    // only while nothing has moved the selection since.
    i32 put_cycle_buffer; // 0 if there is none
    u64 put_cycle_changes;
    isize put_cycle_index;
    SearchShown search_shown;
    Arena cwd_arena;
    Str cwd; // the working directory as of start-up or the last :cd; empty if unknown
    Str home; // the home directory as of start-up; empty if unknown
    bool search_highlight;     // the `search-highlight` setting: matches are drawn
    bool search_hidden;        // :nohlsearch or esc: hidden until the next search
    bool search_smart_case;    // the `search-smart-case` setting
    bool search_wrap_around;   // the `search-wrap-around` setting
    bool search_center;        // the `search-center` setting
    // Whether the "+" and "*" registers reach the system's clipboard or are
    // ordinary registers. Off until the application turns it on, so that an
    // editor made for a test never touches the real clipboard.
    bool use_system_clipboard;
    // Whether text for "+" and "*" that no clipboard program takes is put
    // on the clipboard through the terminal (OSC 52), as it is over ssh.
    // Off until the application turns it on, for the same reason. What is
    // queued in `terminal_out` is for the application to write to the
    // terminal, and then clear, before the next frame.
    bool terminal_clipboard;
    StrBuf terminal_out;
    Arena terminal_arena; // holds terminal_out; reserved with the first yank
    // Whether language servers are started. Off until the application
    // turns it on, for the same reason: an editor made for a test must
    // not start the real servers installed on the machine.
    bool use_language_servers;
    // Whether version control is looked at unasked: the branch read for the
    // status line (vcs_refresh_branch) and each document shown compared with
    // what HEAD has (vcs_diff_sync). Off until the application turns it on,
    // for the same reason: an editor made for a test must not read the
    // repository it happens to be built in, nor run git there. The commands
    // a user gives (the changed files, blame) do not ask this.
    bool use_version_control;
    // Set by the application until its first frame is drawn: a document
    // shown gets its language, and with it the layout the language asks for
    // (its tab width, its unit of indentation), but no grammar is loaded and
    // nothing is parsed, which that frame does not wait for (README, Startup
    // sequence). The frame after it has the colours, and the text where the
    // first frame put it.
    bool syntax_held;
    i32 parse_budget_ms; // synchronous parse budget per frame when a loop is attached

    // The last find-character movement, for repeating it.
    u32 find_char;
    bool find_forward;
    bool find_till; // stop next to the character rather than on it
    bool find_valid;

    // Keys kept for pressing again: macros, and repeating the last insert
    // (see the README, "Macros and repeat").
    // The command being typed, or just run, with its count and register
    // keys; a count past EDITOR_RECENT_MAX says keys were lost.
    Key recent_keys[EDITOR_RECENT_MAX];
    i32 recent_count;
    KeyTape macro; // what has been pressed since recording began
    bool macro_recording;
    u32 macro_register; // where the recording will go
    KeyTape insert;     // the last stay in insert mode, from the keys that began it
    bool insert_open;   // that stay is still going on
    // The selection `i` or `a` began the stay in insert mode from, parked in
    // `insert_kept_doc` (NULL when there is none) so that what is typed
    // carries it along: leaving insert mode puts it back. Moving the cursors
    // in insert mode gives it up (editor_forget_insert_selection).
    DocumentSelection insert_kept;
    Document *insert_kept_doc;
    bool insert_kept_after; // begun by `a`: what is typed joins the selection
    KeyTape replay;     // to be pressed again when the key in hand is done
    isize replay_at;    // while replaying: the one being pressed
    bool replaying;
    // The macros being replayed, one inside another, as the index in `replay`
    // where each ends: `replay_depth` of them, innermost last.
    isize replay_ends[EDITOR_REPLAY_DEPTH_MAX];
    isize replay_depth;

    // A paste arriving in pieces, kept until its last (editor_paste_piece).
    // The arena is reserved with the first piece ever pasted.
    Arena paste_arena;
    StrBuf paste;
    Status paste_status; // the first thing that went wrong with this paste

    i32 width;
    i32 height;

    char message[EDITOR_MESSAGE_MAX]; // shown at the bottom until the next key
    MessageLevel message_level;
    bool message_is_error; // message_level == MESSAGE_ERROR
    // The last EDITOR_MESSAGES_KEPT messages said, oldest overwritten first;
    // `messages_said` counts all of them, so the newest is at
    // (messages_said - 1) % EDITOR_MESSAGES_KEPT.
    EditorMessage messages[EDITOR_MESSAGES_KEPT];
    isize messages_said;
    // The notifications shown, newest first, the timer that puts out the
    // next to go, and the `notification-timeout` setting.
    EditorNotification notifications[EDITOR_NOTIFICATIONS_MAX];
    i32 notification_count;
    LoopTimer *notification_timer;
    i32 notification_timeout_ms;

    // The log (core/log). Its lines are kept in memory until the application
    // calls editor_log_flush, which it does from the first frame on;
    // `log_path` is the file they go to (editor_log_path), open as
    // `log_file` from the first write.
    Log log;
    Str log_path;
    File log_file;

    i64 now_ms; // set by the caller before each key; stamps history
    bool quit;  // the session should end
    i32 exit_code; // the process exit status when the session ends (`:cquit`); 0 if not set
    // The `suspend` command asked for the editor to be sent to the
    // background; the application does so, and clears this, after the key.
    bool suspend;
    // The `redraw` command asked for the whole screen to be drawn again;
    // the application does so, and clears this, after the key.
    bool redraw;
};

MUST_CHECK Status editor_init(Editor *ed, Arena *perm, Arena *scratch, Err *err);
void editor_destroy(Editor *ed);

// --- Buffers -------------------------------------------------------------------

// Shows the file at `path`: the buffer that already holds it, if there is
// one; otherwise a new buffer, or the current one if that is an untouched
// scratch buffer. A file that does not exist yet is not an error: the
// buffer is empty and the file is created on save. If the file cannot be
// read, nothing changes and `err` says why: CX_ERR_IS_DIR for a directory,
// CX_ERR_BAD_NAME for a name the system cannot have, CX_ERR_OVERFLOW when
// EDITOR_BUFFERS_MAX buffers are open already. A new file in a directory
// that does not exist is opened, with a warning that says so. A file of
// FILE_LOAD_BACKGROUND_BYTES or more is shown at once with none of its text,
// which is then read in the background (editor/file_load).
MUST_CHECK Status editor_open(Editor *ed, Str path, Err *err);
// editor_open, then the cursor on `line` (from 1; the last line if there are
// fewer) and `column` (from 1, in display columns; 0 or 1 for the start of
// the line). A file read in the background has no lines yet: the cursor
// goes to the place when its line has arrived, unless it was moved meanwhile.
MUST_CHECK Status editor_open_at(Editor *ed, Str path, isize line, isize column, Err *err);
// Puts the cursor of `d` (one selection) on `line` and `column` as
// editor_open_at does, in the text `d` has now.
MUST_CHECK Status editor_place_cursor(Editor *ed, Document *d, isize line, isize column);
// Opens and shows a new buffer with no file that holds `text`, as unsaved
// text; the cursor is at its start. Replaces an untouched scratch buffer
// as editor_open does.
MUST_CHECK Status editor_open_text(Editor *ed, Str text, Err *err);
// Reads the file at `path` into a new buffer that no window shows, and puts
// it in `*out`. A file that does not exist is an error here,
// CX_ERR_NOT_FOUND; on any failure there is no new buffer, `*out` is NULL
// and `err` says why.
MUST_CHECK Status editor_load_hidden(Editor *ed, Str path, Buffer **out, Err *err);
// Opens and shows a new, empty buffer with no file.
MUST_CHECK Status editor_new_buffer(Editor *ed);
// Makes `b` the buffer being edited, in the window being edited, with the
// view it was last left with.
MUST_CHECK Status editor_show_buffer(Editor *ed, Buffer *b);
// Shows the buffer `by` places along the list from the current one, going
// round the ends.
MUST_CHECK Status editor_step_buffer(Editor *ed, isize by);
// Closes `b`, whatever state it is in. The windows showing it close, but for
// the one being edited when another buffer not already shown in another window
// can take its place (the one last shown there first); when another window is
// open and no unshown buffer remains, that window closes too; closing the last
// buffer in the only window leaves a new scratch buffer.
MUST_CHECK Status editor_close_buffer(Editor *ed, Buffer *b);
// Where `b` is in `ed->buffers`.
isize editor_buffer_index(const Editor *ed, const Buffer *b);
// The name to show for a buffer: its path, or "[scratch]".
Str editor_buffer_name(const Buffer *b);
// The buffer with that id, or NULL if it has been closed.
Buffer *editor_buffer_by_id(Editor *ed, i32 id);
// The buffer whose file is `path` (however it is written), or NULL.
Buffer *editor_buffer_for_path(Editor *ed, Str path);
// How many buffers have changes that are not saved.
isize editor_modified_count(const Editor *ed);
// The buffer other than the one being edited whose text changed most
// recently in this session (saved or not), or NULL if none has.
Buffer *editor_last_modified_buffer(Editor *ed);

// --- Windows -------------------------------------------------------------------

// Splits the window being edited: a new window, to its right if
// `side_by_side`, else below it, shows the same buffer with the same view
// and a copy of its selection, and is the one edited from then on; the old
// window keeps its selection parked. Refused, with a message, when the
// screen has no room for every window to keep a column and a row of text,
// or there are LAYOUT_WINDOWS_MAX windows already.
MUST_CHECK Status editor_split(Editor *ed, bool side_by_side);
// Splits as editor_split does and goes to the file at `path` in the new
// window, as editor_go_to_file does. If the file cannot be opened, the new
// window closes again and the message line says why; the status is returned.
MUST_CHECK Status editor_split_go_to_file(Editor *ed, bool side_by_side, Str path);
// Makes `w` the window being edited, taking its selection back from where it
// was parked. What was being typed becomes an undo step of its own. On
// failure nothing changes.
MUST_CHECK Status editor_focus_window(Editor *ed, Window *w);
// Closes `w`, which is not the only window; the window that takes its room
// (layout_heir) is edited next if `w` was. Its buffer stays open, and keeps
// the window's view for the next window to show it.
MUST_CHECK Status editor_close_window(Editor *ed, Window *w);
// The window across the edge of the one being edited on the `direction` side,
// as the screen is now (layout_neighbour), or NULL.
Window *editor_window_beside(const Editor *ed, LayoutDirection direction);
// The window with that id, or NULL if it has been closed.
Window *editor_window_by_id(Editor *ed, i32 id);
// Fills `rects`, by layout node, with where each window is on the screen:
// its text and, in the row below, its status line, except on a screen of
// two rows or fewer, which has no status lines. When the screen has no room
// for every window to have a column, a row of text and its status line, the
// window being edited has all the room the windows have and the others are
// not shown (all zero); false then.
bool editor_place_windows(const Editor *ed, LayoutRect rects[LAYOUT_NODES_MAX]);
// Where `w` shows text on the screen (editor_place_windows, less the status
// line); all zero if it is not shown.
LayoutRect editor_window_area(const Editor *ed, const Window *w);
// Makes the window being edited `by` columns wider (`across`) or rows taller,
// or narrower or shorter for a negative `by`, as layout_resize does with the
// screen as it is now, each window keeping a column, a row of text and its
// status line. Nothing changes while not every window is shown.
void editor_resize_window(Editor *ed, bool across, i32 by);

// Starts or stops keeping events (EditorEvents); stopping drops those kept.
void editor_listen(Editor *ed, bool on);
// Keeps `event` for the listener, if there is one.
void editor_raise(Editor *ed, EditorEvent event);
// The oldest event kept, taken out into `*out`; false if there is none.
bool editor_take_event(Editor *ed, EditorEvent *out);

// A namespace for decorations (core/decoration.h) that nobody else has: the
// number its owner puts in `Decoration.ns` of what it adds to any document's
// `decorations`, and clears them by.
i32 editor_decoration_namespace(Editor *ed);

// Shows the picker, which the caller has just filled (picker_begin,
// picker_add). With no items there is nothing to pick: says so, using
// `empty_message`, and opens nothing.
// (With no message given, an empty picker opens all the same: for one
// whose items are still to come.) With an event loop and a long list, the
// matching of a kept query is done on a worker (picker_filter_soon).
MUST_CHECK Status editor_open_picker(Editor *ed, const char *empty_message);
// Puts the picker away without choosing.
void editor_close_picker(Editor *ed);

// The line being typed in: the picker's query while the picker is open,
// otherwise the command line.
LineEdit *editor_input(Editor *ed);
// Inserts `text` at the cursor of the line being typed in, as a paste there
// does: up to its first line break, passing over other control characters,
// and stopping where the line is full, which the command line reports.
void editor_input_insert(Editor *ed, Str text);

// Asks for `keys` to be pressed, `count` times over, as soon as the key
// being handled is done. They are copied. Asked for while keys are already
// being replayed, they go in next, ahead of the rest of that replay, as one
// level of nesting deeper than the keys in hand: past EDITOR_REPLAY_DEPTH_MAX
// the whole replay is stopped, with a message. There is a limit to how many
// keys one replay may come to; past it the request is refused with a message.
// Keys with KEY_MOD_PASTE are inserted as pasted text, not pressed.
MUST_CHECK Status editor_replay_keys(Editor *ed, const Key *keys, isize len, isize count);

// Makes `name` the register of the command to come: it outlasts the key
// being handled, which chose it, and is used up by the one after
// (CommandContext.register_name).
void editor_choose_register(Editor *ed, u32 name);

// Records where the cursor is as a place to come back to. Commands that
// move far call this first.
MUST_CHECK Status editor_record_jump(Editor *ed);

// Gives up the selection kept for the stay in insert mode (`insert_kept`), if
// there is one: leaving insert mode then leaves the cursors where they are.
void editor_forget_insert_selection(Editor *ed);
// Makes the `count` ranges the selection of the current document, `primary`
// being the main one. They are put in order and merged as
// selection_from_ranges does.
MUST_CHECK Status editor_select(Editor *ed, const Range *ranges, isize count, isize primary);
// Scrolls the current window's view so that the primary cursor sits on its
// middle row, as `align_view_center` (`z z`) does.
void editor_center_view(Editor *ed);
// Records a jump and opens `path` as editor_open does. If that fails, the
// reason is put in the message line and the status is returned.
MUST_CHECK Status editor_go_to_file(Editor *ed, Str path);
// Goes `count` recorded places back, or forward again. At the end of the
// record it says so in the message line and stays put.
MUST_CHECK Status editor_jump(Editor *ed, bool forward, isize count);

// Returns settings and key bindings to their defaults and then applies the
// configuration file at `path`, or at the standard place if `path` is
// empty. A missing file is not an error, and nor is a faulty one: what is
// wrong is recorded in `ed->config`, summarised in the message line, and
// the rest of the file still applies. Only running out of memory fails.
MUST_CHECK Status editor_load_config(Editor *ed, Str path, Err *err);
// The same from text instead of a file; `name` is used in messages.
MUST_CHECK Status editor_load_config_text(Editor *ed, Str name, Str toml, Err *err);

void editor_resize(Editor *ed, i32 width, i32 height);
// The shape for the terminal's cursor in the frame just rendered: a bar on
// the command line and in pickers, an underline while a command waits for
// the character it acts on, otherwise the setting of the mode.
CursorShape editor_cursor_shape(const Editor *ed);
// The first row of the screen that the windows have: 1 while the buffer line
// is shown above it, 0 otherwise.
i32 editor_view_top(const Editor *ed);
// The rows of the screen that the windows have, but for the last status line:
// with one window, the rows of its text. Pickers and boxes of hints are drawn
// over this, whichever window is being edited.
i32 editor_view_height(const Editor *ed);
// The unit of indentation in force for the document being edited: the one
// its file was found to use (or :indent-style gave), or else its language's
// `indent` unit, or else the `indent` setting. 0 for a tab, else that many
// spaces.
i32 editor_indent(const Editor *ed);
// The columns from one indent stop to the next: the unit's spaces, or a
// tab's width (editor_tab_width) when it is a tab.
i32 editor_indent_width(const Editor *ed);
// The same two for the document of any buffer, shown or not.
i32 editor_buffer_indent(const Editor *ed, const Buffer *b);
i32 editor_buffer_indent_width(const Editor *ed, const Buffer *b);
// How many columns apart the tab stops are in the document being edited: its
// language's `indent.tab-width`, else the `tab-width` setting. A tab is
// drawn to the next stop, and columns (the cursor's, those motions keep)
// are counted by it.
i32 editor_tab_width(const Editor *ed);
// How columns are counted in the document being edited: editor_tab_width
// and the `ambiguous-width` setting.
TextColumns editor_columns(const Editor *ed);

// Makes the document of `b` ready to be written: takes the spaces and tabs
// off the ends of lines and adds a missing final line break, as the document's
// .editorconfig, else its language, else the `trim-trailing-whitespace` and
// `insert-final-newline` settings say (document_tidy: one undo step, a
// read-only document is not touched).
MUST_CHECK Status editor_tidy_for_save(Editor *ed, Buffer *b);

// A key press. Never fails: whatever goes wrong is reported in the message
// line and the editor carries on.
void editor_handle_key(Editor *ed, Key key);
// A mouse report; does nothing while the `mouse` setting is off or a picker or
// the command line is open. Never fails (see editor_handle_key). What it does:
//   - the wheel runs the scroll_up / scroll_down commands with a count of 3,
//     so what the keys do the wheel does, in the window under the pointer
//     (or the one being edited, off the windows), which is edited for that
//     command only;
//   - a left press in a window makes it the one edited; in its text, it puts
//     one cursor on the character under it (past the end of a line, on its
//     last character, or in insert mode at its end), and dragging with the
//     button down selects from there to the character under the pointer, kept
//     to that window; there is no autoscroll while dragging, and dragging in
//     insert mode does nothing;
//   - a left press on a name in the buffer line shows that buffer;
//   - anything else (the message line, a separator, other buttons, movement)
//     is ignored.
// Returns whether it did anything, and so asks for a frame: a report that is
// ignored, or a release, changes nothing on screen.
bool editor_handle_mouse(Editor *ed, const InputEvent *e);
// Pasted text, the whole of one paste: one edit and one undo step. Every
// line break, "\r\n", "\n" or the lone "\r" terminals send, becomes the
// document's (in a prompt or picker, "\n").
void editor_handle_paste(Editor *ed, Str text);
// One piece of a paste as the terminal delivers it; `last` marks the end
// (its piece may be empty). The pieces are kept, and at the end handed to
// editor_handle_paste as one text. A paste longer than EDITOR_PASTE_MAX
// bytes is not inserted at all, and the message line says so.
void editor_paste_piece(Editor *ed, Str piece, bool last);

// Draws the whole screen into `g`, which must be the editor's size.
// `*out_cursor` is where the terminal's own cursor belongs, if it should be
// shown: it is used as the bar in insert mode and on the command line.
MUST_CHECK Status editor_render(Editor *ed, Grid *g, ViewCursor *out_cursor);

// Gives the editor the event loop, and a function to call when it has
// changed something on its own and wants a frame drawn. `wake` may be
// NULL. Before this, nothing in the editor runs in the background: large
// files opened before it start being read now (editor/file_load).
void editor_attach_loop(Editor *ed, Loop *loop, EditorWakeFn wake, void *user);

// Finds out which external tools there are (health_probe) into `health`,
// unless that has been done: for the first feature that needs one, and for
// the application once its first frames are out, so that the feature does
// not have to wait for it.
MUST_CHECK Status editor_probe_health(Editor *ed);
// Same probe on a background worker thread once `loop` is attached, so the
// main thread does not wait for PATH lookups (falls back to synchronous
// `editor_probe_health` if no loop is attached).
MUST_CHECK Status editor_probe_health_soon(Editor *ed);

// The terminal has been given back to this program: what is looked at when
// that happens (the files on disk, the branch, and whether git's HEAD has
// moved under the open documents). The first call also records that the
// terminal reports focus.
void editor_focus_gained(Editor *ed);
// Handles the terminal losing focus: runs auto-save and raises focus_lost.
// Returns whether a frame should be drawn.
bool editor_focus_lost(Editor *ed);
// Asks for a frame: for the editor's own modules, from loop callbacks.
void editor_wake(Editor *ed);

// Fetches and builds the grammar of `language` into the user's runtime
// directory, in the background; the message line says how it went, and a
// file of that language on screen is then coloured. What stops it from
// starting (no event loop, another install going) is said too.
MUST_CHECK Status editor_install_grammar(Editor *ed, Language *language);
// The directory grammars are installed into: the first of the runtime
// directories, which is $CELIX_RUNTIME if that is set and the user's own
// otherwise. Empty before editor_find_runtime.
Str editor_install_dir(const Editor *ed);
// Keeps the "don't ask again" choice of the missing-grammar prompt in the
// system's state directory (STD_DIR_STATE). Reads nothing from disk.
MUST_CHECK Status editor_grammar_prompt_keep(Editor *ed);
// Turns the missing-grammar prompt on or off (for `grammar-prompt` in config
// and `:set`). Turning it on while the loop runs removes a saved dismissal.
void editor_set_grammar_prompt(Editor *ed, bool enabled);
// Turns the missing-grammar prompt off for this session and saves that choice
// in `grammar_prompt_dir` (for the dialog's "No (don't ask again)" button).
MUST_CHECK Status editor_dismiss_grammar_prompt(Editor *ed);

// Brings the syntax tree of the document on screen up to date, for a
// command about to read it. False, having said why in the message line,
// if there is no tree to be had: the file is not in a language with a
// grammar installed, or is still being parsed.
bool editor_syntax_ready(Editor *ed);
// Brings the syntax tree of `d` up to date, as for drawing it, when a
// command may use one but does without. Whatever goes wrong leaves the
// text plain, and is said once: the tree and the language each remember
// that they are not to be tried again.
void editor_refresh_syntax(Editor *ed, Document *d);
// Brings the syntax tree of `d` up to date for drawing it, as for a window:
// its language worked out, and a parse that overruns a frame's budget
// carried on in the background when there is an event loop. Nothing is done
// while the file is still being read, and only the language is worked out
// while `syntax_held` is set. What goes wrong is returned and put in `err`,
// not said. A language found for a buffer's document that it did not
// have raises EDITOR_EVENT_FILE_TYPE.
MUST_CHECK Status editor_update_syntax(Editor *ed, Document *d, Err *err);

// Syntax highlighting is off, and documents are plain text, until there is
// a runtime directory to find grammars and queries in. This adds one, to
// be searched after those already added, and reads the list of languages
// (languages.toml) again from all of them. No grammar is loaded by it.
MUST_CHECK Status editor_add_runtime_dir(Editor *ed, Str dir);
// Adds the usual ones, in the order they are searched: $CELIX_RUNTIME, the
// `runtime` directory among the user's configuration, and the one beside
// the program. The application calls it before its first frame, with
// `syntax_held` set: the languages decide where text goes (their tab
// widths), their grammars only its colour.
MUST_CHECK Status editor_find_runtime(Editor *ed);
// The usual runtime directories, in that order, in `a`, without looking at
// whether they exist: those the system gives no place for are left out.
#define EDITOR_RUNTIME_DIRS 3
MUST_CHECK Status editor_runtime_dirs(Arena *a, Str out[EDITOR_RUNTIME_DIRS], isize *out_count);
// Where the page `name` (INSTALL.md) of celix's documentation is, in `a`,
// written plainly: the first that exists of the places it is installed
// beside the program (<program's directory>/docs on Windows, ../../share/doc/
// celix from there elsewhere; see "Installing and packaging" in the README)
// and the repository a build directory is in (../../docs). CX_ERR_NOT_FOUND
// if it is in none, as when only the program was copied; or how asking the
// system for the program's own path failed.
MUST_CHECK Status editor_doc_path(Arena *a, Str name, Str *out);
// Says that `theme` has changed, so that what each capture of a highlight
// query is drawn in is worked out again for it.
void editor_theme_changed(Editor *ed);

// The file the log is written to: `log_path` if the application set one
// (--log), otherwise celix.log in the log directory (STD_DIR_LOG), which is
// then kept in `log_path`. CX_ERR_NOT_FOUND if the system gives no log
// directory.
MUST_CHECK Status editor_log_path(Editor *ed, Str *out);
// Appends the lines the log has kept to its file, opening the file (and
// making its directory) the first time. Never before the first frame: the
// application calls it from then on. A failure is said once on the message
// line and turns the log off; the caller is never failed for it.
void editor_log_flush(Editor *ed);

// Takes the terminal's report of its background: the default theme is One
// Dark, or `paper` if the terminal is light, until the configuration or
// :theme chooses one (config_theme), whatever comes first or last. Kept
// across a reload of the configuration. Returns true if the theme changed.
bool editor_set_terminal_light(Editor *ed, bool light);

// Sets the message line. printf-style. Control characters become spaces and
// a message over EDITOR_MESSAGE_MAX bytes is cut with "…". The message is
// also kept in `messages`. If the line already holds a message of a higher
// level (a configuration error, when a file is opened next), the new one is
// kept but not shown. An error is MESSAGE_ERROR, anything else MESSAGE_INFO.
void editor_message(Editor *ed, bool is_error, const char *fmt, ...) PRINTF_LIKE(3, 4);
// The same, at the level given.
void editor_message_at(Editor *ed, MessageLevel level, const char *fmt, ...) PRINTF_LIKE(3, 4);
// A notification: kept in `messages` as editor_message keeps it, but shown in
// a corner (EditorNotification) and not on the message line. Asks for a frame.
void editor_notify(Editor *ed, MessageLevel level, const char *fmt, ...) PRINTF_LIKE(3, 4);

// Reads the working directory from the system into `ed->cwd`, which
// editor_display_path goes by. Called when the editor starts and by `:cd`,
// the only things that change it. `ed->cwd` is empty, and CX_ERR_NOT_FOUND
// returned, if the system will not say.
MUST_CHECK Status editor_refresh_cwd(Editor *ed);

// `path` as it is shown to a person: below the current directory, relative to
// it; below the home directory (`ed->home`), starting with "~"; otherwise as
// it is. A view into `path` or into the scratch arena.
Str editor_display_path(Editor *ed, Str path);

#endif
