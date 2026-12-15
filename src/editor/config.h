// Config: reading config.toml and applying it to the editor.
//
//   [editor]
//   tab-width = 8
//   which-key = true          # the hints for a half-typed key sequence
//   which-key-delay = 0       # milliseconds to wait before showing them
//   escape-delay = 25         # milliseconds a lone ESC waits to be part of a sequence
//
//   [keys.normal]
//   C-s = ":write"                        # a typed command
//   X = "extend_line_below"               # a command, by name
//   A-j = ["extend_line_below", "yank"]   # several, run in order
//   g = { q = ":quit" }                   # a sequence: g then q
//   Z = "no_op"                           # unbind
//   "A-x" = "@j j d"                      # a macro: these keys, pressed as if typed
//
// A binding that makes unreachable one the user made before (a key runs a
// command or leads on, never both) is reported, and stands; replacing what
// the defaults bind that way is not. A table of keys may name its group for
// the which-key hints: space = { "+name" = "Leader", w = "..." }. A binding
// may be given a description, shown there in place of its command's, by
// writing it as a table of what it runs and the description:
// x = { "+run" = "yank", "+desc" = "Copy" }. A macro is pressed after the
// rest of the binding is done, so in a list it can only be last, and a macro
// cannot be run from inside a macro.
//
// A binding that names a command there is none of is a problem, and the keys
// stay as they were. It is kept, though, as the file is read before a
// command can be registered (editor/command.h): if every command it names is
// there later, the binding is made then and its problems are withdrawn.
//
//   [keys.insert]
//   j = { k = "normal_mode" }
//
//   [theme]
//   inherits = "terminal"                           # the theme to start from
//   keyword = "magenta"                             # a colour: the foreground
//   "function.builtin" = { fg = "accent", modifiers = ["bold"] }
//   "ui.selection" = { bg = "#3a3d41" }
//   "diagnostic.error" = { underline = { style = "curl", color = "red" } }
//
//   [theme.palette]
//   accent = "#ffb454"                              # names for colours
//
// or, with nothing laid over the theme chosen, at the top of the file:
//
//   theme = "paper"
//
// Bindings are laid over the defaults one key at a time; nothing has to be
// restated. The modes are normal, insert, select, prompt and picker.
//
// A theme is chosen by name: a built-in one (editor/theme.h), else the file
// themes/<name>.toml in the user's configuration directory, else in a
// runtime directory. A theme file is written as [theme] is, at its top
// level, with a [palette] table, and may inherit another theme by name; the
// palettes of the themes it inherits are its too. Theme styles are laid over
// the theme beneath one name at a time; a style that is given replaces the
// one beneath whole. The names are in editor/theme.h, the colours,
// modifiers and underlines too. A name with a dot in it must be in quotes.
//
// A faulty file never stops the editor. Each problem is recorded with its
// line, and everything that is right in the file still takes effect.
#ifndef CELIX_EDITOR_CONFIG_H
#define CELIX_EDITOR_CONFIG_H

#include "base/base.h"
#include "editor/editor.h"

// Applies TOML text to the editor, on top of whatever is set already.
// Problems are appended to `ed->config`. Fails only if memory runs out.
MUST_CHECK Status config_apply(Editor *ed, Str toml);

// Applies the text of the workspace's file, read from `path`, as config_apply
// does, with the difference that it is not trusted: it cannot set `shell`, nor
// bind a typed command or a macro. Its problems name `path`.
MUST_CHECK Status config_apply_workspace(Editor *ed, Str path, Str toml);

// Writes the settings reference in Markdown to `out`: for every setting its
// name, the values it takes, its value in `ed` (the defaults, if nothing was
// applied) and its documentation. Uses `scratch` and leaves it as it found it.
MUST_CHECK Status config_settings_reference(const Editor *ed, Arena *scratch, StrBuf *out);

// Sets the setting called `name` (one of those under [editor]) for the
// session, from the text a person typed: a whole number, `true` or `false`,
// or one of the words the setting allows. Checked as the file is. A bad name
// or value is CX_ERR_NOT_FOUND or CX_ERR_INVALID_ARG, with the allowed
// range or words in `err`, and changes nothing.
MUST_CHECK Status config_set(Editor *ed, Str name, Str value, Err *err);

// The value of the setting called `name`, as `config_set` takes it, in `a`.
// Fails as `config_set` does for a bad name.
MUST_CHECK Status config_get(const Editor *ed, Arena *a, Str name, Str *out, Err *err);

// Flips a setting that is true or false. CX_ERR_INVALID_ARG for any other.
MUST_CHECK Status config_toggle(Editor *ed, Str name, Err *err);

// Binds keys for the session, from the text of `:bind <mode> <keys> -> <steps>`
// after the command name. The mode is one `[keys.<mode>]` takes; the keys
// are in key notation; the steps are what a binding in the file may be: a
// command name, ":" and a typed command, or "@" and keys, written one after
// another and separated by a ";" word. A "@" step takes the rest of the line,
// so it can only be last. `:bind <mode> <keys> +name -> <name>` names the
// group the keys lead to, as the "+name" entry of a key table does, and
// `:bind <mode> <keys> +desc -> <description>` describes the binding the keys
// have, as a "+desc" entry does (an empty one cannot be given: bind the keys
// again to be rid of it). A command must be there to be bound: `:bind` does
// not wait for one as the file does. Keys written as pasted text (paste:)
// are refused, in a "@" macro they are accepted. Lasts until the
// configuration is reloaded.
// CX_ERR_NOT_FOUND for an unknown mode or command, CX_ERR_INVALID_ARG for
// anything else malformed, with the reason in `err`. If the binding takes the
// place of one the user made before, `*out_notice` (in scratch memory) says
// so; the new binding stands. It is empty otherwise.
MUST_CHECK Status config_bind(Editor *ed, Str line, Str *out_notice, Err *err);

// Removes a binding for the session: `:unbind <mode> <keys>`. Unbinding keys
// that lead to more removes them all. CX_ERR_NOT_FOUND if the keys are not
// bound, or as config_bind for a bad line.
MUST_CHECK Status config_unbind(Editor *ed, Str line, Err *err);

// Makes the bindings of the file that were kept back because they named a
// command that was not there, where every command named now is, and
// withdraws the problems recorded for them: command_register calls it. Uses
// the scratch arena and leaves it as it found it.
MUST_CHECK Status config_command_arrived(Editor *ed);

// The name of the keymap at `index` among those `[keys.<mode>]` takes, or
// NULL past the last.
const char *config_key_mode_name(isize index);

// Says that the terminal has no kitty keyboard protocol (celix --health, which
// asks no terminal, says it of any), so that keys it cannot tell apart
// (key_legacy_alias) are one. Adds a problem for each binding the user made
// that has such a key, and does the same after every later load of the
// configuration.
MUST_CHECK Status config_report_legacy_keys(Editor *ed);

// Makes the theme called `name` the editor's for the session, with nothing
// laid over it: `:theme <name>`. A name that is neither built in nor a
// theme file is CX_ERR_NOT_FOUND (CX_ERR_INVALID_ARG if it is not a plain
// file name), with the reason in `err`, and changes nothing. Problems in
// the file, or the files it inherits, are added to `ed->config` as those of
// the configuration are, and what is right still applies.
MUST_CHECK Status config_theme(Editor *ed, Str name, Err *err);

// The directories theme files are looked for in, in order: `themes` in the
// user's configuration directory (STD_DIR_CONFIG), then `themes` in each
// runtime directory (those added, or the usual ones before any is). In `a`.
#define CONFIG_THEME_DIRS_MAX (1 + LANGUAGES_RUNTIME_DIRS_MAX)
MUST_CHECK Status config_theme_dirs(const Editor *ed, Arena *a, Str out[CONFIG_THEME_DIRS_MAX],
                                    isize *out_count);

// Where the configuration file is looked for when none is named:
// `config.toml` in the user's configuration directory (STD_DIR_CONFIG).
// CX_ERR_NOT_FOUND if the system gives no such directory.
MUST_CHECK Status config_default_path(Arena *a, Str *out);

#endif
