// Cursor: how a selection range relates to the block cursor on screen.
//
// Outside insert mode every range covers at least one character, and the
// cursor is the character at the range's moving end: the last character of
// a forward range, the first of a backward one. Moving the cursor one
// character moves that one-character range; extending keeps the far end
// where it is. There is no separate "cursor position": the selection is the
// only state, and these functions are how commands read and write it.
//
// In insert mode ranges are empty (a bar between two characters) and none
// of this applies.
#ifndef CELIX_EDITOR_CURSOR_H
#define CELIX_EDITOR_CURSOR_H

#include "base/base.h"
#include "core/rope.h"
#include "core/selection.h"

// Start of the character the cursor is on.
isize cursor_pos(Rope text, Range r);

// The range after moving the cursor to the character starting at `pos`.
// Without `extend` the result is just that character. With it, the range
// stretches from the character the anchor was on to the new one, turning
// around if the cursor crosses the anchor.
Range cursor_move(Rope text, Range r, isize pos, bool extend);

// A range with something in it: an empty range becomes the character after
// it (nothing can be done at the very end of the text, where it stays
// empty), keeping its goal. Other ranges are returned unchanged.
Range cursor_widen(Rope text, Range r);

#endif
