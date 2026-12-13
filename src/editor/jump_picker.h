// Jump picker: choosing a place from the jump list (jumps.h) by its file,
// line and the text of the line, newest first.
#ifndef CELIX_EDITOR_JUMP_PICKER_H
#define CELIX_EDITOR_JUMP_PICKER_H

#include "base/base.h"

typedef struct CommandContext CommandContext;

// Opens the picker on the places in the jump list, each shown as "name:line
// text of the line". Choosing one records where the editor is as a jump, as
// other jumps do, and puts a cursor at the place. An empty list is said so
// in the message line.
MUST_CHECK Status jump_picker_open(const CommandContext *cc);

#endif
