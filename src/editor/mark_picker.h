// Mark commands: setting a named place (marks.h), going to one, and
// choosing one from a list.
#ifndef CELIX_EDITOR_MARK_PICKER_H
#define CELIX_EDITOR_MARK_PICKER_H

#include "base/base.h"

typedef struct CommandContext CommandContext;

// Wait for a key naming a mark, then set it to the primary selection (and
// say so), or go to it. Going records where the editor was as a jump. A key
// that is not a mark name, or a mark not set, is said in the message line.
MUST_CHECK Status mark_picker_set(const CommandContext *cc);
MUST_CHECK Status mark_picker_go(const CommandContext *cc);

// Opens the picker on the marks that are set, each shown as "name file:line
// text of the line", in the order of their names. Choosing one goes to it.
MUST_CHECK Status mark_picker_open(const CommandContext *cc);

#endif
