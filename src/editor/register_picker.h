// Register picker: choosing the register for the next command from the
// registers that hold something.
#ifndef CELIX_EDITOR_REGISTER_PICKER_H
#define CELIX_EDITOR_REGISTER_PICKER_H

#include "base/base.h"

typedef struct CommandContext CommandContext;

// Opens the picker on the registers that hold something, each shown as its
// name and the start of its first value (as `:reg` shows them). Choosing one
// selects it for the next command, as `"` and its name do. If none holds
// anything, says so in the message line.
MUST_CHECK Status register_picker_open(const CommandContext *cc);

// Opens the picker on the yank history, the newest first, each entry shown as
// the start of its first value. Choosing one pastes it after the selections
// (command_paste_history). If nothing has been yanked, says so in the
// message line.
MUST_CHECK Status yank_picker_open(const CommandContext *cc);

#endif
