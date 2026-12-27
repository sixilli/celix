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
//
// The text is a Str (regex_find) or a stretch of a rope (RegexScan, which
// searches the rope without copying it out whole and finds exactly what
// regex_find finds on the same bytes).
#ifndef CELIX_CORE_REGEX_H
#define CELIX_CORE_REGEX_H

#include "base/base.h"
#include "core/rope.h"
#include "core/strbuf.h"

typedef enum RegexFlag {
    REGEX_CASELESS = 1 << 0,
    // Case-insensitive unless the pattern itself contains a capital letter.
    REGEX_SMART_CASE = 1 << 1,
    // A match may be empty (`^`, `x*` where there is no "x"): for replacing,
    // where inserting at such a place is the point.
    REGEX_EMPTY_MATCHES = 1 << 2
} RegexFlag;

// All zero is a valid "no regex": it can be destroyed, and must not be
// searched with.
typedef struct Regex {
    void *code;    // the compiled pattern
    void *match;   // where a search leaves its result; reused between searches
    void *context; // the limit on how long one search may run
    // The bytes before where a match is tried that the pattern may look at
    // (look-behind, "\b", "^"): enough for its longest look-behind and one
    // character more, at four bytes a character.
    isize behind;
    // False if the pattern can tell where a search began ("\G") or can stop
    // it moving on to later starting points ("(*COMMIT)" and the other
    // verbs): a RegexScan then cannot start a search again part of the way,
    // and copies all the rest of the text into its window at once.
    bool restartable;
    // Whether the machine code for partial matching (RegexScan) was asked for.
    bool partial_compiled;
    bool empty_matches; // compiled with REGEX_EMPTY_MATCHES
} Regex;

// Compiles `pattern`. A faulty pattern is CX_ERR_INVALID_ARG, with the
// reason and where in the pattern it is in `err`.
MUST_CHECK Status regex_compile(Str pattern, u32 flags, Regex *out, Err *err);
void regex_destroy(Regex *re);

// Finds the first match that starts at or after byte `from` of `text`.
// `*out_found` says whether there is one; `[*out_from, *out_to)` is where.
// Unless compiled with REGEX_EMPTY_MATCHES a match is never empty: a pattern
// that could match nothing at all, such as `x*`, matches only where it
// matches something. Text before `from` is
// still seen by `^`, `\b` and look-behind.
//
// CX_ERR_BUSY if the search was abandoned because the pattern needs an
// unreasonable amount of work on this text (catastrophic backtracking):
// the editor must stay responsive whatever a user types as a pattern.
MUST_CHECK Status regex_find(Regex *re, Str text, isize from, bool *out_found, isize *out_from,
                             isize *out_to);

// --- Searching a rope --------------------------------------------------------
//
// PCRE2 reads contiguous memory, so a RegexScan copies the rope into a
// window of its own and searches that, asking PCRE2 for a "hard" partial
// match: one that stops and says so as soon as deciding would need a byte
// past the window's end. Only then does the window move on or grow. A search
// that finds nothing in a window moves on to the next, keeping the bytes
// before it that the pattern may look back at; one that runs into the end
// starts again from where that attempt began, in a window that reaches
// further (twice as far, if the attempt alone fills the window). A window
// never ends inside a character or just after a line break (where PCRE2 says
// "^" does not match at the end of the text rather than that it cannot tell).
// Memory is a window, not the document, unless one attempt reads further or
// the pattern is not `restartable`.
//
// Successive searches reuse the window: walking every match of a document
// copies each byte about once. The same allowance of work per byte as
// regex_find applies to each window.

// The size a window starts at.
#define REGEX_SCAN_WINDOW ((isize)KB(64))

// Asked before each window is filled; true ends the search.
typedef bool (*RegexScanStopFn)(void *user);

typedef struct RegexScan {
    Regex *re;
    Arena *arena; // where the window is
    Rope text;    // retained by the caller for as long as the scan is used
    isize first_window;
    u8 *window;
    isize cap;
    // The window holds text[begin, end), searched as part of text[lo, hi).
    bool held;
    isize lo, hi, begin, end;
    RegexScanStopFn stop; // NULL: nothing stops it
    void *stop_user;
} RegexScan;

// Starts a scan of `text` for `re`, with windows from `window` bytes (callers
// pass REGEX_SCAN_WINDOW; tests something tiny). Allocates nothing yet.
void regex_scan_init(RegexScan *s, Regex *re, Arena *a, Rope text, isize window);

// Makes the scan's searches give up with CX_ERR_CANCELLED once `stop(user)`
// is true: for a search on a worker thread that may be told its result is no
// longer wanted. A search is not stopped inside a window, so one that is
// stopped has read at most a window more.
void regex_scan_stop_when(RegexScan *s, RegexScanStopFn stop, void *user);

// What regex_find gives for the bytes [lo, hi) of the text copied out as one
// Str, searched from `from`, with positions in the rope: `^`, `$`, `\A`, `\z`
// and look-behind see only [lo, hi). Requires lo <= from <= hi <= text.len.
// CX_ERR_BUSY as regex_find; CX_ERR_OOM if a window cannot be had;
// CX_ERR_CANCELLED if stopped (regex_scan_stop_when).
MUST_CHECK Status regex_scan_find(RegexScan *s, isize lo, isize hi, isize from, bool *out_found,
                                  isize *out_from, isize *out_to);

// Where capture group `group` (0 is the whole match) of the match the last
// regex_scan_find found is in the rope: false, with an empty span, if the
// pattern has no such group or the match did not use it. Only until the
// next search with the same Regex.
bool regex_scan_group(const RegexScan *s, i32 group, isize *out_from, isize *out_to);

// Appends `literal` to `out` as a pattern that matches exactly that text.
MUST_CHECK Status regex_escape(StrBuf *out, Str literal);

// True if no character of `pattern` means anything but itself, so that it
// matches its own text only (in either case, if compiled so): a match of
// it with more such text after it is then a match of it too.
bool regex_is_literal(Str pattern);

// Appends to `out` the pattern that finds what the Lua pattern `pattern`
// finds: Lua's classes ("%a", "%d", "[%w_]"), its shortest repeat ("-"),
// and "^" and "$" as the start and end of the whole text, never of a line.
// Letters and digits are Unicode's here, where Lua's are ASCII's.
// CX_ERR_UNSUPPORTED for "%b" and "%f", which have no like; CX_ERR_INVALID_ARG
// for a pattern Lua would not take (it ends in "%", or in an open "[").
MUST_CHECK Status regex_from_lua_pattern(StrBuf *out, Str pattern);

#endif
