// Commands: every action a user can take, by name.
//
// A command is a name, a function and a line of documentation. The built-in
// ones are one table; more can be registered while the editor runs
// (command_register). Keymaps refer to a command by its id: for a built-in
// one its index in the table, for a registered one a number after those.
// The command palette, the generated reference and configuration refer to
// them by name. There is no other way to make the editor do something, which
// is what guarantees that anything can be rebound.
//
// Typed commands (`:write`, `:quit`) are a second, smaller table of things
// that take an argument typed on the command line.
#ifndef CELIX_EDITOR_COMMAND_H
#define CELIX_EDITOR_COMMAND_H

#include "base/base.h"
#include "core/text.h"
#include "editor/editor.h"

// --- The command context ---------------------------------------------------------
//
// A command is a function over a CommandContext: the editor, the window,
// buffer, view and document it acts on, and the count and register typed for
// it. (A plugin call's context, agents/PLUGINS.md, is another thing: what a
// call into Lua may spend.)
//
// Made by command_context, on the stack, just before a command runs, and
// gone when it returns; nothing keeps one. The dispatchers make it: editor.c
// for a key bound to a command (so also for macros and `.`, which press keys
// again, and for the mouse wheel), for each step of a binding of several
// steps, and for an argument key (NextKeyFn); the palette for the command
// chosen; the explorer for a second click on a row (explorer_open);
// typed_command_run for a typed command, which gets its argument beside it.
//
// A command reads its context and never writes it. `window`, `buffer`, `view`
// and `doc` are the focus as the command found it: a command that moves the
// focus (shows another buffer, opens a file, splits, closes or goes to a
// window, jumps) reads the new focus from `ed` afterwards, and to run another
// command's work there makes a new context with command_context. The next
// command's context is made again by the dispatcher.
//
// The count and the register are taken from the editor (Editor.count,
// Editor.register_name) and are cleared there by the dispatcher after the
// command, in one place (editor.c), not by the command (a key that runs no
// command, such as one typed as text, drops them too); they stay for the
// argument key of a command that waits for one, and a register chosen
// (editor_choose_register) stays for the command that follows. Only
// `normal_mode` and command_goto_line use the count up at once, so that a
// later step of the same binding has none. What runs a command that no key
// asked for (the mouse wheel) gives it a count of its own and leaves the
// editor's alone (command_run_counted).
//
// Helpers that a command shares with code outside commands (typing in insert
// mode, a picker's choice, the work of a typed command) take the Editor and
// read the focus from it, as it is when they run.
typedef struct CommandContext {
    Editor *ed;
    Window *window;    // the window being edited
    Buffer *buffer;    // the buffer it shows
    View *view;        // the window's view (&window->view)
    Document *doc;     // the buffer's document (&buffer->doc)
    isize count;       // the number typed before the command; 0 if none was
    u32 register_name; // the register chosen with `"` for the command; 0 if none was
    Arena *scratch;    // the editor's scratch arena, reset before every key
    // What was typed after the name of a registered command run from the
    // command line (command_run_typed), trimmed; empty when a key ran it.
    Str argument;
} CommandContext;

// The context for a command run now: the editor's focus as it stands, and
// the count and register given.
CommandContext command_context(Editor *ed);

// A command changes the editor and reports failure as a Status. It need not
// produce an error message: the caller shows one built from the Status if
// the command set none.
typedef Status (*CommandFn)(const CommandContext *cc);

typedef struct Command {
    const char *name;
    CommandFn fn;
    const char *doc;
} Command;

// The built-in commands, as the table has them, whatever is registered.
isize command_count(void);
const Command *command_at(isize index);
// The index of the built-in command called `name`, or -1.
isize command_find(Str name);

// --- Commands registered at run time ---------------------------------------------
//
// A registered command is a command like any other: bound by name in the
// default table's way, in config.toml and by `:bind`, listed by the palette,
// described by which-key and the key reference from its doc string.
//
// Names. A name no built-in command has makes a new command. A built-in
// command's name takes that command's place: its id and its keys stay, they
// now run the registered function, and command_info says so (`replaced`);
// removing the registration brings the built-in back. A name registered at
// run time already is refused (CX_ERR_EXISTS): remove the first one first.
//
// The configuration is read before anything is registered, so a binding in
// it may name a command that comes later: the binding is made when a command
// of that name is registered (editor/config.h says how it is reported until
// then).
//
// Removing a registered command leaves its id and its keys: they say that
// there is no such command, until one is registered under the name again.
//
// A registered command can also be typed after ":", with what follows its
// name as an argument (CommandContext.argument). Its name is looked for
// before the typed commands' names and aliases, so a registered command
// called as a typed one is (`write`, `w`) takes that typed command's place,
// as one called as a built-in command takes the built-in's.

// Registers a command. `name` and `doc` are copied into `a`, which also
// holds what the registry grows by and must live as long as the editor.
// `name` is not empty. CX_ERR_EXISTS if a command was registered under the
// name already. The configuration's bindings that waited for the name are
// made (config_command_arrived).
MUST_CHECK Status command_register(Editor *ed, Arena *a, Str name, Str doc, CommandUserFn fn,
                                   void *user);

// Removes what command_register did for `name`. CX_ERR_NOT_FOUND if nothing
// is registered under it.
MUST_CHECK Status command_unregister(Editor *ed, Str name);

// The id of the command called `name`, built in or registered, or -1; -1 too
// for one that was removed.
isize command_lookup(const Editor *ed, Str name);

// Ids run from 0 to one less than this: the built-in commands, then those
// registered, the removed ones among them.
isize command_id_count(const Editor *ed);

// What the command with id `id` is now.
typedef struct CommandInfo {
    const char *name;
    const char *doc; // of a replaced built-in, the registered one's; "" for a removed command
    bool available;  // false for a removed command: it has a name and nothing to run
    bool replaced;   // a built-in command whose place a registered one has taken
    bool registered; // registered at run time (a replaced built-in too), removed or not
} CommandInfo;

CommandInfo command_info(const Editor *ed, isize id);

// The id of the registered command called `name` that has not been removed,
// as typed after ":"; -1 if there is none.
isize command_typed_lookup(const Editor *ed, Str name);

// Runs the registered command with id `id` (command_typed_lookup) with a
// context made for it now that has `argument`.
MUST_CHECK Status command_run_typed(Editor *ed, isize id, Str argument);

// Runs the command with id `id` with a context made for it now. A removed
// command is CX_ERR_NOT_FOUND, with a message.
MUST_CHECK Status command_run(Editor *ed, isize id);

// The same with `count` as the command's count and no register, for what
// runs a command that no key asked for: the count and the register typed
// for the command to come are neither used nor touched.
MUST_CHECK Status command_run_counted(Editor *ed, isize id, isize count);

// --- The default key bindings ----------------------------------------------------

typedef struct DefaultBinding {
    u32 modes;           // one bit per keymap it is in: 1 << Mode, 1 << KEYMAP_POPUP
    const char *keys;    // in key notation, space-separated for a sequence
    const char *command; // a command name
} DefaultBinding;

isize default_binding_count(void);
const DefaultBinding *default_binding_at(isize index);

// The name of a group of keys, shown in the hints in place of a count of
// what follows ("space w" is "Window").
typedef struct DefaultGroup {
    u32 modes;        // as DefaultBinding
    const char *keys; // in key notation; the keys must lead to more keys
    const char *name;
} DefaultGroup;

isize default_group_count(void);
const DefaultGroup *default_group_at(isize index);

// --- Typed commands ----------------------------------------------------------------

typedef Status (*TypedCommandFn)(const CommandContext *cc, Str argument);

typedef struct TypedCommand {
    const char *name;
    const char *aliases; // other names, space-separated; "" if none
    TypedCommandFn fn;
    const char *doc;
} TypedCommand;

isize typed_command_count(void);
const TypedCommand *typed_command_at(isize index);
// The index of the typed command with this name or alias, or -1.
isize typed_command_find(Str name);
// True if the argument of the typed command at `index` is a file name: one
// that tab completes as such.
bool typed_command_takes_path(isize index);

// Runs a line as typed after the ":" : a command name, optionally followed
// by an argument, with a context made for it now. The name of a registered
// command (command_typed_lookup) runs that command. An empty line does
// nothing. An unknown name is reported in the message line and returns
// CX_ERR_NOT_FOUND.
MUST_CHECK Status typed_command_run(Editor *ed, Str line);

// What `:write`, `:buffer-close`, `:buffer-close-others` and `:config-open`
// do with no argument, as registered commands (typed.c).
MUST_CHECK Status command_save_buffer(const CommandContext *cc);
// Writes buffer `b` as `:write` does the one being edited, without the
// dialog and the message: the file must have a name, not be still read in the
// background (CX_ERR_BUSY), not have changed on disk (CX_ERR_CHANGED) nor be
// read-only unless `force`; the text is tidied for saving first. `err`, which
// may be NULL, says what failed.
MUST_CHECK Status command_write_buffer(Editor *ed, Buffer *b, bool force, Err *err);
MUST_CHECK Status command_close_buffer(const CommandContext *cc);
MUST_CHECK Status command_close_other_buffers(const CommandContext *cc);
MUST_CHECK Status command_open_config(const CommandContext *cc);
// Yanks the messages of the diagnostics under the primary cursor, one value
// each, into the register `register_name` (one character), or the
// clipboard's if it is empty. CX_ERR_NOT_FOUND, with a message, if there are
// none.
MUST_CHECK Status command_yank_diagnostics(Editor *ed, Str register_name);
// Asks, in the dialog, whether to close `b`, which has unsaved changes, all
// the same (CX_ERR_BUSY once asked).
MUST_CHECK Status command_ask_close_buffer(Editor *ed, const Buffer *b);
// Lists the buffers again in the buffer picker if that is the picker open,
// keeping what was typed and the place in the list (command.c).
MUST_CHECK Status command_relist_buffer_picker(Editor *ed);

// --- For the editor ----------------------------------------------------------------

// What `G` does with a count of `line` (1-based; 0 for the last line): the
// cursors go to the start of that line, clamped to the last, and where they
// left from is recorded as a jump. The count typed, if any, is used up
// (Editor.count), so that a later step of the same binding has none.
MUST_CHECK Status command_goto_line(Editor *ed, isize line);

// What undo, redo, earlier, later and `:revision` do: `n` is how many times
// for undo and redo, how many revisions for earlier and later, and the
// revision's number for HISTORY_REVISION. Having nowhere to go is a
// message, not a failure.
MUST_CHECK Status command_history_move(Editor *ed, HistoryMove move, isize n);

// What `:sort` and `:rsort` do, in one transaction: with several
// selections, the texts they hold are reordered among them, byte-wise
// (`descending` for the reverse order). With a single selection, its lines
// are sorted in place. Anything else is a message and no change.
MUST_CHECK Status command_sort_selections(Editor *ed, bool descending);

// What `:reflow` does, in one transaction: the lines each selection touches
// are filled to `width` display columns (see core/reflow.h), and the new
// text is selected. `width` is at least 1.
MUST_CHECK Status command_reflow_selections(Editor *ed, isize width);

// What `:line-ending lf` or `crlf` does: makes `ending` the document's, and
// rewrites every line break in the text that differs, in one transaction.
// Undoing it brings back the old line breaks but not the old ending.
MUST_CHECK Status command_set_line_ending(Editor *ed, TextLineEnding ending);

// The character a key stands for, where a command takes "any character" as
// its argument; 0 if the key is not a character.
u32 command_key_char(Key key);

// True while a command waits for a register's name (`"`, or `C-r` in insert
// mode), which is when the registers are listed.
bool command_awaits_register(const Editor *ed);

// True while `goto_word` waits for the keys of a label, which is when the
// window being edited shows them (`ed->jump_labels`).
bool command_awaits_jump_label(const Editor *ed);

// True while `flash` is active: the viewport dims to the backdrop, matches of
// `ed->flash_query` highlight, and one-character labels jump on press.
bool command_awaits_flash(const Editor *ed);

// Recomputes the visible flash matches, single-key labels (`ed->jump_labels`
// and `ed->flash_targets`), and nearest Enter target (`ed->flash_nearest`)
// for the focused window. When `out_search` is non-NULL and the query is
// non-empty, hands out the compiled pattern for highlighting matches (caller
// must call `regex_destroy`); otherwise `*out_search` is zeroed.
MUST_CHECK Status command_flash_prepare(Editor *ed, Regex *out_search);

// Inserts pasted text at every cursor, as it is. Not a command, because it
// takes the text as an argument.
MUST_CHECK Status command_insert_text(Editor *ed, Str text);

// Puts text pasted from the terminal into the document: at every cursor in
// insert mode; in any other mode before every selection, as `P` does, where
// it ends up selected.
MUST_CHECK Status command_paste_text(Editor *ed, Str text);

// Pastes entry `index` of the yank history (0 is the newest) after every
// selection, as `p` does, and arms `paste_cycle` to go on from it. A message
// if there is no such entry.
MUST_CHECK Status command_paste_history(Editor *ed, isize index);

// The registers a typed command can name for yanking and pasting.
typedef enum CommandRegister {
    COMMAND_REGISTER_DEFAULT,
    COMMAND_REGISTER_CLIPBOARD,
    COMMAND_REGISTER_PRIMARY // the primary selection; where there is none, a plain register
} CommandRegister;

typedef enum CommandRegisterOp {
    COMMAND_OP_YANK_MAIN,   // the primary selection
    COMMAND_OP_YANK_JOIN,   // every selection, as one value
    COMMAND_OP_PASTE_AFTER,
    COMMAND_OP_PASTE_BEFORE,
    COMMAND_OP_PASTE_REPLACE
} CommandRegisterOp;

// Does `op` with the register `which`, as the keys do, a paste as many times
// as the context's count. `separator` goes between the selections of a join;
// empty means the document's line break.
MUST_CHECK Status command_register_op(const CommandContext *cc, CommandRegister which,
                                      CommandRegisterOp op, Str separator);

// Types one character at every cursor: what insert mode does with any key
// that is a character and is not bound to something else. With the
// `auto-pairs` setting, each cursor does what autopair_typed says: a bracket
// or quote may bring its closer, the cursor going between, and a closer
// already next to the cursor is typed over. Every cursor ends up after the
// character typed.
MUST_CHECK Status command_insert_char(Editor *ed, u32 codepoint);

// Opens the command line for `kind` of input, holding `text` (its first
// line), with the cursor at its end. A command line already open is
// abandoned first.
MUST_CHECK Status command_open_prompt(Editor *ed, PromptKind kind, Str text);
MUST_CHECK Status command_open_plugin_prompt(Editor *ed, Str label, Str initial,
                                             Status (*accept)(Editor *, Str, void *), void *user);

// After a command in normal or select mode: makes sure every range covers
// at least one character, as those modes require.
MUST_CHECK Status command_normalize_selection(Editor *ed);

#endif
