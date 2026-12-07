// Fuzzy: matching what someone typed against a list of names, the way a
// picker does. "edc" matches "src/editor/command.c": the letters must
// appear in order, not together.
//
// A match gets a score, higher for better. What makes a match good:
// letters next to each other; letters at the start of a word (after '/',
// '_', '-', '.', a space, or where lower case turns to upper); and little
// left over before the first and after the last. Scores are only for
// comparing matches of the same pattern.
//
// Letter case is ignored unless the pattern has a capital in it (ASCII
// letters only: other characters must match exactly).
#ifndef CELIX_CORE_FUZZY_H
#define CELIX_CORE_FUZZY_H

#include "base/base.h"
#include "mem/arena.h"

// Longer texts still match, but all with the same low score; a longer
// pattern matches nothing. (The text limit is what keeps scoring on the
// stack: it uses about twenty bytes for each byte of text.)
#define FUZZY_TEXT_MAX 512
#define FUZZY_PATTERN_MAX 64

// The score every match of a text over FUZZY_TEXT_MAX gets.
#define FUZZY_SCORE_MIN (-1000000)

// True if `pattern` matches `text`, with the score of the best way of
// matching it. An empty pattern matches everything, with score 0.
bool fuzzy_score(Str pattern, Str text, i32 *out_score);

// The same, also giving where in `text` each byte of the pattern matched in
// that best way: `positions` has room for `pattern.len` entries. Uses
// `scratch` for working memory and leaves it as it found it; false if
// there is no match or no memory.
bool fuzzy_positions(Arena *scratch, Str pattern, Str text, isize *positions);

#endif
