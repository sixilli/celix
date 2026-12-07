// Regex: regular expressions over a piece of UTF-8 text, by way of PCRE2.
//
// The syntax is PCRE2's (Perl-style). Every pattern is compiled the same
// way, so that a pattern means the same thing wherever it is typed:
//   - `^` and `$` match at the start and end of every line, and a line may
//     end in "\n", "\r\n" or "\r";
//   - `.` does not match a line break;
//   - `\w`, `\d`, `\b` and case-insensitivity follow Unicode;
//   - text that is not valid UTF-8 is never matched and never an error.
//
// A Regex wraps heap objects that belong to PCRE2, which is why, unlike
// most of core/, it has a destroy function. It is otherwise pure: the same
// pattern and text always give the same answer.
#ifndef CELIX_CORE_REGEX_H
#define CELIX_CORE_REGEX_H

#include "base/base.h"
#include "core/strbuf.h"

typedef enum RegexFlag {
    REGEX_CASELESS = 1 << 0,
    // Case-insensitive unless the pattern itself contains a capital letter.
    REGEX_SMART_CASE = 1 << 1
} RegexFlag;

// All zero is a valid "no regex": it can be destroyed, and must not be
// searched with.
typedef struct Regex {
    void *code;    // the compiled pattern
    void *match;   // where a search leaves its result; reused between searches
    void *context; // the limit on how long one search may run
} Regex;

// Compiles `pattern`. A faulty pattern is CX_ERR_INVALID_ARG, with the
// reason and where in the pattern it is in `err`.
MUST_CHECK Status regex_compile(Str pattern, u32 flags, Regex *out, Err *err);
void regex_destroy(Regex *re);

// Finds the first match that starts at or after byte `from` of `text`.
// `*out_found` says whether there is one; `[*out_from, *out_to)` is where.
// A match is never empty: a pattern that could match nothing at all, such
// as `x*`, matches only where it matches something. Text before `from` is
// still seen by `^`, `\b` and look-behind.
//
// CX_ERR_BUSY if the search was abandoned because the pattern needs an
// unreasonable amount of work on this text (catastrophic backtracking):
// the editor must stay responsive whatever a user types as a pattern.
MUST_CHECK Status regex_find(Regex *re, Str text, isize from, bool *out_found, isize *out_from,
                             isize *out_to);

// Appends `literal` to `out` as a pattern that matches exactly that text.
MUST_CHECK Status regex_escape(StrBuf *out, Str literal);

#endif
