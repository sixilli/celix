// Commands: every action a user can take, by name.
//
// A command is a name, a function and a line of documentation, in one
// table. Keymaps refer to commands by their index in that table; the
// command palette, the generated reference and configuration refer to them
// by name. There is no other way to make the editor do something, which is
// what guarantees that anything can be rebound.
//
// Typed commands (`:write`, `:quit`) are a second, smaller table of things
// that take an argument typed on the command line.
#ifndef CELIX_EDITOR_COMMAND_H
#define CELIX_EDITOR_COMMAND_H

#include "base/base.h"
#include "core/text.h"
#include "editor/editor.h"

// A command changes the editor and reports failure as a Status. It need not
// produce an error message: the caller shows one built from the Status if
// the command set none.
typedef Status (*CommandFn)(Editor *ed);

typedef struct Command {
    const char *name;
    CommandFn fn;
    const char *doc;
} Command;

isize command_count(void);
const Command *command_at(isize index);
// The index of the command called `name`, or -1.
isize command_find(Str name);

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

typedef Status (*TypedCommandFn)(Editor *ed, Str argument);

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
// by an argument. An empty line does nothing. An unknown name is reported
// in the message line and returns CX_ERR_NOT_FOUND.
MUST_CHECK Status typed_command_run(Editor *ed, Str line);

// What `:write`, `:buffer-close`, `:buffer-close-others` and `:config-open`
// do with no argument, as registered commands (typed.c).
MUST_CHECK Status command_save_buffer(Editor *ed);
// Writes buffer `b` as `:write` does the one being edited, without the
// dialog and the message: the file must have a name, not be still read in the
// background (CX_ERR_BUSY), not have changed on disk (CX_ERR_CHANGED) nor be
// read-only unless `force`; the text is tidied for saving first. `err`, which
// may be NULL, says what failed.
MUST_CHECK Status command_write_buffer(Editor *ed, Buffer *b, bool force, Err *err);
MUST_CHECK Status command_close_buffer(Editor *ed);
MUST_CHECK Status command_close_other_buffers(Editor *ed);
MUST_CHECK Status command_open_config(Editor *ed);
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
// left from is recorded as a jump.
MUST_CHECK Status command_goto_line(Editor *ed, isize line);

// What undo, redo, earlier and later do: `n` is how many times for undo and
// redo, and how many revisions for earlier and later. Having nowhere to go
// is a message, not a failure.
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

// Inserts pasted text at every cursor, as it is. Not a command, because it
// takes the text as an argument.
MUST_CHECK Status command_insert_text(Editor *ed, Str text);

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

// Does `op` with the register `which`, as the keys do. `separator` goes
// between the selections of a join; empty means the document's line break.
MUST_CHECK Status command_register_op(Editor *ed, CommandRegister which, CommandRegisterOp op,
                                      Str separator);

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

// After a command in normal or select mode: makes sure every range covers
// at least one character, as those modes require.
MUST_CHECK Status command_normalize_selection(Editor *ed);

#endif
