// Substitute: a Vim-style substitute command line, ":s/old/new/g", taken
// apart. What it is applied to, and how, is the editor's (editor/search.c).
//
//   [range] s[ubstitute] <d> pattern [<d> replacement [<d> flags]]
//
// The range is nothing (the lines of the selections), "'<,'>" (the same, as
// Vim writes the visual area), "%" (every line), or one or two line
// addresses separated by ",": a number counting from 1, "." for the line of
// the cursor, "$" for the last line. Two addresses the wrong way round are
// swapped.
//
// The delimiter <d> is any ASCII character but a letter, a digit, a blank,
// "\\", '"' and "|". The pattern is the editor's regular expression syntax
// (core/regex.h) as written: "\<d>" in it is <d> itself, as it is to PCRE2.
// An empty pattern means the last one searched for.
//
// In the replacement, "&" and "\0" are the whole match, "\1" to "\9" its
// groups (nothing for a group that took no part), "\n" and "\r" a line break,
// "\t" a tab, and a backslash before any other character that character
// ("\&", "\\", "\<d>"). The flags are "g" (every match on a line, not only
// the first), "i" (letter case does not count) and "I" (it does).
#ifndef CELIX_CORE_SUBSTITUTE_H
#define CELIX_CORE_SUBSTITUTE_H

#include "base/base.h"
#include "mem/arena.h"

// SubstitutePart.group for a piece of text as it is, and for a line break.
#define SUBSTITUTE_TEXT (-1)
#define SUBSTITUTE_LINE_BREAK (-2)

// One piece of the replacement: `text`, or group `group` of the match (0 is
// the whole of it), or a line break.
typedef struct SubstitutePart {
    i32 group;
    Str text;
} SubstitutePart;

// What the flags say of letter case.
typedef enum SubstituteCase {
    SUBSTITUTE_CASE_DEFAULT, // as searching has it
    SUBSTITUTE_CASE_IGNORE,  // "i"
    SUBSTITUTE_CASE_MATCH    // "I"
} SubstituteCase;

typedef struct Substitute {
    // The lines of the selections; otherwise lines `first_line` to
    // `last_line`, counting from 0.
    bool selections;
    isize first_line;
    isize last_line;
    Str pattern; // empty: the last one searched for
    const SubstitutePart *parts;
    isize part_count;
    bool every; // "g"
    SubstituteCase letter_case;
} Substitute;

// True if `line` (a command line, without the ":") is a substitute command:
// a range, if any, then "s" or "substitute" and nothing or no letter or
// digit after it. Whether the rest is right is substitute_parse's question.
bool substitute_is_command(Str line);

// Takes apart `line`, one for which substitute_is_command is true. `cursor`
// is the line of the cursor and `last` the last line, for "." and "$", both
// counting from 0. The parts are in `a`, and point into `line` and `a`.
// CX_ERR_INVALID_ARG, with what is wrong in `err`, for a line that is not
// one: no pattern, a delimiter that cannot be one, a line past `last`, a
// flag that is not one of those above.
MUST_CHECK Status substitute_parse(Arena *a, Str line, isize cursor, isize last, Substitute *out,
                                   Err *err);

#endif
