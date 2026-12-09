// Command palette: every command by name, with its doc string and the keys
// bound to it, in a picker.
#ifndef CELIX_EDITOR_PALETTE_H
#define CELIX_EDITOR_PALETTE_H

#include "base/base.h"

typedef struct Editor Editor;

// Opens the picker on the commands, each shown as "name  [keys]  doc", the
// keys being those the current mode's keymap binds to it, up to three.
// Choosing one runs it as its key would. Left out are the commands that
// act on an open command line or picker (names starting `prompt_`,
// `picker_` and `input_`), which have nothing to act on once the palette
// has closed, and the placeholders `no_op` and `not_implemented`.
MUST_CHECK Status palette_open(Editor *ed);

#endif
