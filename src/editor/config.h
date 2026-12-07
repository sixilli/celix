// Config: reading config.toml and applying it to the editor.
//
//   [editor]
//   tab-width = 8
//   which-key = true          # the hints for a half-typed key sequence
//   which-key-delay = 0       # milliseconds to wait before showing them
//
//   [keys.normal]
//   C-s = ":write"                        # a typed command
//   X = "extend_line_below"               # a command, by name
//   A-j = ["extend_line_below", "yank"]   # several, run in order
//   g = { q = ":quit" }                   # a sequence: g then q
//   Z = "no_op"                           # unbind
//
//   [keys.insert]
//   j = { k = "normal_mode" }
//
//   [theme]
//   inherits = "terminal"                           # the built-in theme to start from
//   keyword = "magenta"                             # a colour: the foreground
//   "function.builtin" = { fg = "accent", modifiers = ["bold"] }
//   "ui.selection" = { bg = "#3a3d41" }
//
//   [theme.palette]
//   accent = "#ffb454"                              # names for colours
//
// Bindings are laid over the defaults one key at a time; nothing has to be
// restated. The modes are normal, insert, select, prompt and picker.
//
// Theme styles are laid over the built-in theme one name at a time; a
// style that is given replaces the built-in one whole. The names are in
// editor/theme.h and syntax/scope.h, the colours and modifiers in
// editor/theme.h. A name with a dot in it must be in quotes.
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

// The directory that holds what the user gives celix: its configuration
// file, and a `runtime` directory of grammars and queries of their own.
// <user config directory>/celix. CX_ERR_NOT_FOUND if the system gives no
// such directory.
MUST_CHECK Status config_user_dir(Arena *a, Str *out);

// Where the configuration file is looked for when none is named:
// <user config directory>/celix/config.toml. CX_ERR_NOT_FOUND if the
// system gives no such directory.
MUST_CHECK Status config_default_path(Arena *a, Str *out);

#endif
