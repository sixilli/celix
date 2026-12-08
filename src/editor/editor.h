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
#include "core/key.h"
#include "core/rope.h"
#include "core/strbuf.h"
#include "editor/document.h"
#include "editor/file_picker.h"
#include "editor/global_search.h"
#include "editor/grammar_install.h"
#include "editor/jumps.h"
#include "editor/keymap.h"
#include "editor/language_servers.h"
#include "editor/languages_file.h"
#include "editor/picker.h"
#include "editor/registers.h"
#include "editor/theme.h"
#include "editor/view.h"
#include "editor/which_key.h"
#include "mem/arena.h"
#include "mem/pool.h"
#include "platform/loop.h"
#include "syntax/language.h"

typedef enum Mode {
    MODE_NORMAL,
    MODE_INSERT,
    MODE_SELECT, // like normal, but movement extends the selection
    MODE_PROMPT, // typing on the command line
    MODE_PICKER, // choosing from a list
    MODE_COUNT
} Mode;

const char *mode_name(Mode mode);

typedef struct Editor Editor;

// See `wake` below.
typedef void (*EditorWakeFn)(void *user);

// A command that needs one more key as its argument (the character to find,
// the character to replace with) sets one of these; the next key pressed
// goes to it instead of to the keymap.
typedef Status (*NextKeyFn)(Editor *ed, Key key);

#define EDITOR_PROMPT_MAX 512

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
    PROMPT_GLOBAL_SEARCH    // a pattern to look for in every file
} PromptKind;

// True for the kinds whose line is a pattern applied to the document, and
// shown at work as it is typed (search.h).
static inline bool prompt_kind_previews(PromptKind kind) {
    return kind != PROMPT_COMMAND && kind != PROMPT_GLOBAL_SEARCH;
}

// What a key runs when it is bound, in the configuration, to more than one
// plain command: a list of steps, each a command or a typed command line.
typedef struct ActionStep {
    i32 command; // an index into the command table, or -1 for a typed line
    Str typed;   // the line, without its ":"
} ActionStep;

typedef struct Action {
    ActionStep *steps;
    isize count;
} Action;

// What was found, and what was wrong, in the configuration file.
typedef struct ConfigProblem {
    i32 line; // 1-based; 0 if the problem is not tied to a line
    Str text;
} ConfigProblem;

#define CONFIG_PROBLEMS_KEPT 64

typedef struct ConfigReport {
    Str path;   // the file looked for; empty if none could be worked out
    bool found; // it existed and was read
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
    View view;
    i32 id; // 1, 2, 3... in the order opened; not reused within a session
    BufferServer server;
    isize history_drops_told; // the document's `history_drops` the user has been told of
} Buffer;

#define EDITOR_BUFFERS_MAX 1024

// When the row of open buffers' names is shown at the top of the screen.
typedef enum EditorBufferline {
    EDITOR_BUFFERLINE_MULTIPLE, // while more than one buffer is open
    EDITOR_BUFFERLINE_ALWAYS,
    EDITOR_BUFFERLINE_NEVER
} EditorBufferline;

// The longest paste taken in.
#define EDITOR_PASTE_MAX MB(64)

struct Editor {
    Arena *perm;    // lives as long as the editor
    Arena *scratch; // reset before every key and every frame

    Arena rope_arena;
    RopePool ropes;

    // The open buffers, in the order they were opened. There is always at
    // least one, and one of them is being edited: `buffer`. `doc` and
    // `view` point into it, so that commands can say `ed->doc`; only
    // editor_show_buffer changes any of the three.
    Pool buffer_pool;
    Buffer *buffers[EDITOR_BUFFERS_MAX];
    isize buffer_count;
    Buffer *buffer;
    Document *doc;
    View *view;
    Buffer *last_buffer; // the one shown before this one, if it is still open
    i32 next_buffer_id;
    Jumps jumps; // places to go back to, across all buffers
    // The languages there are. Grammars load on first use, and only once
    // there is a runtime directory to load them from.
    Languages languages;
    LanguagesFileReport languages_report; // what was wrong with languages.toml, if anything

    Theme theme;
    i32 tab_width;
    i32 scrolloff;            // lines kept between the cursor and the view's edges
    ViewNumbers line_numbers; // what the gutter numbers lines by
    EditorBufferline bufferline;

    // Everything that comes from configuration lives in one arena, so that
    // reloading is: reset it, bind the defaults, apply the file again.
    Arena config_arena;
    ConfigReport config;
    bool config_is_default; // nothing has been applied since the last reset
    struct {
        Action *items;
        isize len;
        isize cap;
    } actions;

    Mode mode;
    Keymap keymaps[MODE_COUNT];
    i32 key_state;                         // position in the current mode's keymap
    Key pending_keys[KEYMAP_MAX_SEQUENCE]; // keys typed so far in a sequence
    i32 pending_count;
    isize count;        // number typed before a command, 0 if none
    isize goal_column;  // for runs of vertical movement; negative when not in one
    bool vertical_move; // set by a command that wants goal_column kept
    NextKeyFn next_key; // set by a command waiting for its argument key

    // The command line.
    u8 prompt[EDITOR_PROMPT_MAX];
    i32 prompt_len;
    Mode prompt_return; // the mode to go back to
    PromptKind prompt_kind;
    // The selection and the view from when a pattern's command line was
    // opened: the starting point for showing its effect while it is typed.
    Arena prompt_arena;
    Selection prompt_selection;
    View prompt_view;

    // The picker: one at a time, open while the mode is MODE_PICKER.
    Picker picker;

    // The event loop, once there is one: what background work runs on.
    // NULL before the first frame, and in an editor that never gets one
    // (--health, most tests); features that need it then say so.
    Loop *loop;
    // Called when something has changed with no key having been pressed
    // (results arriving): whoever draws the frames draws another.
    EditorWakeFn wake;
    void *wake_user;
    GlobalSearch global_search;
    FilePicker file_picker;
    LanguageServers language_servers;
    WhichKey which_key; // the hints for a half-typed key sequence
    GrammarInstall grammar_install;
    u32 surround_from; // "m r": the pair being replaced, between its two keys
    LoopTimer *picker_timer; // set while the picker's matching is to be carried on
    Mode picker_return; // the mode to go back to

    // Registers (see the README). `register_name` is the one chosen with
    // `"` for the next command, 0 if none was; `register_fresh` says it was
    // chosen by the key just handled, so that it is not forgotten at once.
    Registers registers;
    u32 register_name;
    bool register_fresh;
    // Whether the "+" and "*" registers reach the system's clipboard or are
    // ordinary registers. Off until the application turns it on, so that an
    // editor made for a test never touches the real clipboard.
    bool use_system_clipboard;
    // Whether language servers are started. Off until the application
    // turns it on, for the same reason: an editor made for a test must
    // not start the real servers installed on the machine.
    bool use_language_servers;

    // The last find-character movement, for repeating it.
    u32 find_char;
    bool find_forward;
    bool find_till; // stop next to the character rather than on it
    bool find_valid;

    // Keys kept for pressing again: macros, and repeating the last insert
    // (see the README, "Macros and repeat").
    Key recent_keys[KEYMAP_MAX_SEQUENCE]; // the key sequence being typed, or just run
    i32 recent_count;
    KeyTape macro; // what has been pressed since recording began
    bool macro_recording;
    u32 macro_register; // where the recording will go
    KeyTape insert;     // the last stay in insert mode, from the keys that began it
    bool insert_open;   // that stay is still going on
    KeyTape replay;     // to be pressed again when the key in hand is done
    isize replay_at;    // while replaying: the one being pressed
    bool replaying;

    // A paste arriving in pieces, kept until its last (editor_paste_piece).
    // The arena is reserved with the first piece ever pasted.
    Arena paste_arena;
    StrBuf paste;
    Status paste_status; // the first thing that went wrong with this paste

    i32 width;
    i32 height;

    char message[240]; // shown at the bottom until the next key
    bool message_is_error;

    i64 now_ms; // set by the caller before each key; stamps history
    bool quit;  // the session should end
};

MUST_CHECK Status editor_init(Editor *ed, Arena *perm, Arena *scratch, Err *err);
void editor_destroy(Editor *ed);

// --- Buffers -------------------------------------------------------------------

// Shows the file at `path`: the buffer that already holds it, if there is
// one; otherwise a new buffer, or the current one if that is an untouched
// scratch buffer. A file that does not exist yet is not an error: the
// buffer is empty and the file is created on save. If the file cannot be
// read, nothing changes and `err` says why.
MUST_CHECK Status editor_open(Editor *ed, Str path, Err *err);
// Opens and shows a new, empty buffer with no file.
MUST_CHECK Status editor_new_buffer(Editor *ed);
// Makes `b` the buffer being edited.
MUST_CHECK Status editor_show_buffer(Editor *ed, Buffer *b);
// Shows the buffer `by` places along the list from the current one, going
// round the ends.
MUST_CHECK Status editor_step_buffer(Editor *ed, isize by);
// Closes `b`, whatever state it is in. If it was being edited, the buffer
// last shown before it takes its place; closing the only buffer leaves a
// new scratch buffer.
MUST_CHECK Status editor_close_buffer(Editor *ed, Buffer *b);
// Where `b` is in `ed->buffers`.
isize editor_buffer_index(const Editor *ed, const Buffer *b);
// The name to show for a buffer: its path, or "[scratch]".
Str editor_buffer_name(const Buffer *b);
// The buffer whose file is `path` (however it is written), or NULL.
Buffer *editor_buffer_for_path(Editor *ed, Str path);
// How many buffers have changes that are not saved.
isize editor_modified_count(const Editor *ed);

// Shows the picker, which the caller has just filled (picker_begin,
// picker_add). With no items there is nothing to pick: says so, using
// `empty_message`, and opens nothing.
// (With no message given, an empty picker opens all the same: for one
// whose items are still to come.)
MUST_CHECK Status editor_open_picker(Editor *ed, const char *empty_message);
// Puts the picker away without choosing.
void editor_close_picker(Editor *ed);

// Asks for `keys` to be pressed, `count` times over, as soon as the key
// being handled is done. They are copied. Asked for while keys are already
// being replayed, they go in next, ahead of the rest of that replay. There
// is a limit to how many keys one replay may come to; past it the request
// is refused with a message.
MUST_CHECK Status editor_replay_keys(Editor *ed, const Key *keys, isize len, isize count);

// Records where the cursor is as a place to come back to. Commands that
// move far call this first.
MUST_CHECK Status editor_record_jump(Editor *ed);
// Makes the `count` ranges the selection of the current document, `primary`
// being the main one. They are put in order and merged as
// selection_from_ranges does.
MUST_CHECK Status editor_select(Editor *ed, const Range *ranges, isize count, isize primary);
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
// The first row of the screen that shows text: 1 while the buffer line is
// shown above it, 0 otherwise.
i32 editor_view_top(const Editor *ed);
// Rows of the screen that show text.
i32 editor_view_height(const Editor *ed);

// A key press. Never fails: whatever goes wrong is reported in the message
// line and the editor carries on.
void editor_handle_key(Editor *ed, Key key);
// Pasted text, the whole of one paste: one edit and one undo step. Line
// breaks sent as "\r\n" or a lone "\r" become "\n".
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
// NULL. Before this, nothing in the editor runs in the background.
void editor_attach_loop(Editor *ed, Loop *loop, EditorWakeFn wake, void *user);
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

// Brings the syntax tree of the document on screen up to date, for a
// command about to read it. False, having said why in the message line,
// if there is no tree to be had: the file is not in a language with a
// grammar installed, or is still being parsed.
bool editor_syntax_ready(Editor *ed);

// Syntax highlighting is off, and documents are plain text, until there is
// a runtime directory to find grammars and queries in. This adds one, to
// be searched after those already added, and reads the list of languages
// (languages.toml) again from all of them. No grammar is loaded by it.
MUST_CHECK Status editor_add_runtime_dir(Editor *ed, Str dir);
// Adds the usual ones, in the order they are searched: $CELIX_RUNTIME, the
// `runtime` directory among the user's configuration, and the one beside
// the program. Call it after the first frame, not before: highlighting is
// not needed to show text.
MUST_CHECK Status editor_find_runtime(Editor *ed);

// Sets the message line. printf-style.
void editor_message(Editor *ed, bool is_error, const char *fmt, ...) PRINTF_LIKE(3, 4);

#endif
