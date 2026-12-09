// Text objects that need no syntax tree: a word, a paragraph, and what
// lies between a pair of brackets or quotes.
//
// Each has two forms. Inside is the thing itself: the word, the lines of
// the paragraph, what is between the brackets. Around takes its trimmings
// too: the blank after the word, the blank lines after the paragraph, the
// brackets themselves.
//
// Pairs are found by counting characters, with no knowledge of the
// language: a bracket in a string or a comment counts like any other, and
// a quote with a backslash before it is still a quote.
#ifndef CELIX_CORE_TEXTOBJECT_H
#define CELIX_CORE_TEXTOBJECT_H

#include "base/base.h"
#include "core/rope.h"

// The word the character at `pos` is part of. A word is a run of letters,
// digits and underscores, or a run of other marks; with `big`, any run of
// characters that are not blank. On a blank, the run of blanks. Around a
// word is the word and the blanks after it on the line (those before it,
// if there are none after). False at the end of the text or on a line break.
bool textobject_word(Rope r, isize pos, bool big, bool around, isize *out_from, isize *out_to);

// The paragraph the line holding `pos` is in: the lines above and below
// that have something on them, whole, line breaks included. On a line with
// nothing on it (blanks do not count), the run of such lines. Around a
// paragraph is the paragraph and the empty lines after it.
bool textobject_paragraph(Rope r, isize pos, bool around, isize *out_from, isize *out_to);

// The delimiters a character stands for when it names a pair: either
// bracket of ( ) [ ] { } < >, or a quote ' " ` which is its own partner.
// False for any other character.
bool textobject_delimiters(u32 ch, u32 *out_open, u32 *out_close);

// The innermost pair of `open` and `close` that has all of [from, to)
// within it. A range that is one of the two delimiters itself counts as
// within its pair, and so does a range that is the whole pair. Brackets
// may nest and are matched by counting; a quote
// is paired with the next on the same line, the first with the second,
// the third with the fourth. Inside is what is between the two; around
// includes them. False if there is no such pair.
bool textobject_pair(Rope r, isize from, isize to, u32 open, u32 close, bool around,
                     isize *out_from, isize *out_to);

// The same for whichever of ( ) [ ] { } is innermost.
bool textobject_any_pair(Rope r, isize from, isize to, bool around, isize *out_from,
                         isize *out_to);

// The partner of the bracket at `pos`, one of ( ) [ ] { } < >, found by
// counting the brackets of its kind on the way. Only the bytes of
// [from, to) are looked at, which bounds the cost on a large text: false,
// and `*out` is `pos`, if `pos` is not a bracket within them or its partner
// is not within them either.
bool textobject_matching_bracket(Rope r, isize pos, isize from, isize to, isize *out);

#endif
