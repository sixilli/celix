// Auto-pairs: brackets and quotes typed in pairs. Given the characters on
// either side of a bar cursor and the one typed, says what typing it does;
// the editor carries that out.
//
// The pairs in force are given as a `pairs` string: each pair is its opener
// then its closer, in UTF-8, one pair after another, with nothing between.
// A pair whose opener and closer are the same is a quote.
#ifndef CELIX_CORE_AUTOPAIR_H
#define CELIX_CORE_AUTOPAIR_H

#include "base/base.h"

// The pairs of a language that does not say: () [] {} "" '' and ``.
#define AUTOPAIR_DEFAULT_PAIRS "()[]{}\"\"''``"

typedef enum AutoPairAction {
    AUTOPAIR_INSERT, // insert the character alone
    AUTOPAIR_PAIR,   // insert it and its closer, with the cursor between them
    AUTOPAIR_OVER,   // the character is already next: move the cursor over it
} AutoPairAction;

// What typing `typed` between `before` and `after` does. Either of those is
// 0 at the start or the end of the text.
// - A closer, or a quote, that is the same as `after` is typed over.
// - An opener or a quote is paired only where `after` is 0, a space or a
//   line break, or a closing bracket; a quote also not straight after a
//   word character (an apostrophe in "don't").
AutoPairAction autopair_typed(Str pairs, u32 before, u32 typed, u32 after);

// The closer of the pair that `opener` opens; 0 if it opens none.
u32 autopair_closer(Str pairs, u32 opener);

#endif
