// Global search: a pattern looked for in every file below a directory,
// with the lines that match shown in a picker as they are found.
//
// The looking is done by ripgrep (`rg`), run as a child process: it is
// fast, honours ignore files, and skips binary files. If it is not
// installed the search says so and does nothing else. The pattern is
// ripgrep's kind of regular expression, close to but not the same as the
// editor's own; letter case is "smart", as everywhere.
//
// Results arrive while the picker is open and can be narrowed by typing,
// like any picker's. Choosing one opens the file at the line. Leaving the
// picker ends the search.
//
// Files with unsaved changes are searched as they are on disk; the picker's
// note says how many such buffers there are.
//
// The line typed for a search may begin with options, ended by the first
// word that is not one (or by "--", for a pattern that starts with "-F"
// or "-g"):
//   -F          the pattern is literal text, not a regular expression;
//   -g GLOB     only files whose path matches GLOB (ripgrep's globs; a
//               "!" in front leaves them out). Given up to four times;
//               a glob cannot hold spaces.
#ifndef CELIX_EDITOR_GLOBAL_SEARCH_H
#define CELIX_EDITOR_GLOBAL_SEARCH_H

#include "base/base.h"
#include "core/last_line.h"
#include "platform/process.h"

typedef struct Editor Editor;

// More matching lines than this and the search stops, saying there are more.
#define GLOBAL_SEARCH_MAX_RESULTS 50000
// The longest line of ripgrep's output that is read; longer ones (a path
// of several kilobytes) are passed over.
#define GLOBAL_SEARCH_LINE_MAX 4096

#define GLOBAL_SEARCH_GLOBS_MAX 4

typedef struct GlobalSearchOptions {
    Str globs[GLOBAL_SEARCH_GLOBS_MAX]; // views, which must outlive the call to start
    isize glob_count;
    bool literal; // the pattern is text, not a regular expression
} GlobalSearchOptions;

typedef struct GlobalSearch {
    Process *process; // NULL when no search is running
    isize found;
    // What the paths in the picker are relative to, in the picker's arena;
    // empty for the current directory.
    Str root;
    // Output is cut into pieces anywhere: the start of a line whose end
    // has not come yet is kept here.
    u8 partial[GLOBAL_SEARCH_LINE_MAX];
    isize partial_len;
    bool overlong; // the line being read is too long, and is being skipped
    // The last line ripgrep printed as an error, to show if it fails.
    LastLine error;
} GlobalSearch;

// Splits what was typed for a search into its options and its pattern (a
// view into `line`). A malformed option is CX_ERR_INVALID_ARG, explained
// in `err`.
MUST_CHECK Status global_search_parse(Str line, GlobalSearchOptions *out, Str *out_pattern,
                                      Err *err);

// Starts a search for `pattern` in the files below `root` ("." for the
// current directory), ending any search already running, and opens the
// picker for its results. `options` may be NULL. Whatever stops it from
// starting (no pattern, no ripgrep, no event loop) is said in the message
// line and is not a failure.
MUST_CHECK Status global_search_start(Editor *ed, Str pattern, Str root,
                                      const GlobalSearchOptions *options);

// Ends the search if one is running. The results already found stay.
void global_search_stop(Editor *ed);

#endif
