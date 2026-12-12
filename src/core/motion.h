// Motions: where a cursor goes. Each function takes a position in a text
// and returns another. They are pure and know nothing about selections,
// modes or keys; how a motion changes a selection (move, extend, select what
// was crossed) is decided by the command that uses it.
//
// Positions are byte offsets on grapheme cluster boundaries. Results are
// always within [0, r.len]. A count of zero or less does nothing.
#ifndef CELIX_CORE_MOTION_H
#define CELIX_CORE_MOTION_H

#include "base/base.h"
#include "core/rope.h"
#include "core/text.h"

// --- Characters ------------------------------------------------------------

// `count` grapheme clusters right or left, stopping at the ends of the text.
isize motion_right(Rope r, isize pos, isize count);
isize motion_left(Rope r, isize pos, isize count);

// --- Between lines -------------------------------------------------------------

// `count` lines down or up, keeping the display column where possible.
//
// `*goal_column` carries the column the cursor is aiming for across a run
// of vertical moves, so that passing through a short line does not lose it.
// Pass a negative value to start a run: it is set from `pos`. Any other
// kind of movement should reset it to negative.
isize motion_down(Rope r, isize pos, isize count, TextColumns cols, isize *goal_column);
isize motion_up(Rope r, isize pos, isize count, TextColumns cols, isize *goal_column);

// --- Words ---------------------------------------------------------------------
//
// A word is a run of word characters (letters, digits, underscore) or a run
// of punctuation. With `big` set, a word is any run of non-blank characters.
//
// Words do not reach across lines. A motion that comes to the end of a
// line (or, going backward, the start of one) stops there, and a motion
// that starts at a line break first steps over it, and over any empty
// lines, without that counting as its move.

// `pos` moved past any line breaks directly ahead of it (or, not `forward`,
// directly behind it): where a word motion from `pos` really starts.
isize motion_skip_line_breaks(Rope r, isize pos, bool forward);

// `pos` moved forward (or backward) over code points whose text_word_kind
// is `kind`.
isize motion_skip_forward(Rope r, isize pos, bool big, int kind);
isize motion_skip_backward(Rope r, isize pos, bool big, int kind);

// Start of the next word after `pos`.
isize motion_next_word_start(Rope r, isize pos, bool big);
// Start of the word `pos` is in, or of the previous word if `pos` is
// already at a start or between words.
isize motion_prev_word_start(Rope r, isize pos, bool big);
// End of the word `pos` is in (the position just past its last character),
// or of the next word if `pos` is already at an end or between words.
isize motion_next_word_end(Rope r, isize pos, bool big);

// --- Sub-words ------------------------------------------------------------------
//
// The parts of a name: a run of capitals, a capital with the small letters
// after it, a run of small letters, of digits or of punctuation. Underscores
// and blanks lie between parts. HTTPServer_v2 is HTTP, Server, v and 2. Line
// breaks are met as they are for words.

// Start of the next part after `pos`.
isize motion_next_subword_start(Rope r, isize pos);
// Start of the part `pos` is in, or of the previous part if `pos` is
// already at a start or between parts.
isize motion_prev_subword_start(Rope r, isize pos);
// End of the part `pos` is in, or of the next part if `pos` is already at an
// end or between parts.
isize motion_next_subword_end(Rope r, isize pos);

// The starts of the words that begin in [from, to), in order, as the motions
// above see words: a cluster that is not blank or a line break and is of
// another kind than the one before it. Writes at most `cap` to `out` and
// returns how many. `from` is a cluster boundary.
isize motion_word_starts(Rope r, isize from, isize to, bool big, isize *out, isize cap);
// The end of the word that starts at `pos` (a start from motion_word_starts):
// the position just past its last character.
isize motion_word_end(Rope r, isize pos, bool big);

// --- Paragraphs ------------------------------------------------------------------
//
// A paragraph is a run of lines with something on them, together with the
// blank lines after it (text_line_is_blank). Results are line starts.

// The start of the paragraph after the one `pos` is in, `count` times over:
// past the rest of its lines and the blank lines after them. r.len if the
// text ends first.
isize motion_next_paragraph(Rope r, isize pos, isize count);
// The start of the paragraph `pos` is in, if `pos` is past it; otherwise of
// the one before; `count` times over. 0 if the text starts first.
isize motion_prev_paragraph(Rope r, isize pos, isize count);

#endif
