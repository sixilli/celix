// Command palette: every command by name, with its doc string and the keys
// bound to it, in a picker.
#ifndef CELIX_EDITOR_PALETTE_H
#define CELIX_EDITOR_PALETTE_H

#include "base/base.h"

typedef struct CommandContext CommandContext;

// Opens the picker on the commands worth choosing from a list, each shown
// as what it does and then the keys the current mode's keymap binds to it,
// up to three. Choosing one runs it as its key would. Left out are the
// commands one key of this mode runs (a list is no quicker), those that
// have keys only in another mode or keymap (typing, the command line, a
// picker, a menu, a dialog: they have nothing to act on once the palette has
// closed), and the placeholders `no_op` and `not_implemented`. The one
// exception is the explorer's keymap: while its panel is shown its commands
// act on the tree whether or not it has the focus, so they are listed, with
// the explorer's keys.
MUST_CHECK Status palette_open(const CommandContext *cc);

#endif
