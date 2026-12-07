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
    u32 modes;           // one bit per Mode the binding applies in: 1 << mode
    const char *keys;    // in key notation, space-separated for a sequence
    const char *command; // a command name
} DefaultBinding;

isize default_binding_count(void);
const DefaultBinding *default_binding_at(isize index);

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

// Runs a line as typed after the ":" : a command name, optionally followed
// by an argument. An empty line does nothing. An unknown name is reported
// in the message line and returns CX_ERR_NOT_FOUND.
MUST_CHECK Status typed_command_run(Editor *ed, Str line);

// --- For the editor ----------------------------------------------------------------

// Inserts typed or pasted text at every cursor. Not a command, because it
// takes the text as an argument; insert mode calls it for any key that is a
// character and is not bound to something else.
MUST_CHECK Status command_insert_text(Editor *ed, Str text);

// After a command in normal or select mode: makes sure every range covers
// at least one character, as those modes require.
MUST_CHECK Status command_normalize_selection(Editor *ed);

#endif
