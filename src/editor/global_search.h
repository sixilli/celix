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
#ifndef CELIX_EDITOR_GLOBAL_SEARCH_H
#define CELIX_EDITOR_GLOBAL_SEARCH_H

#include "base/base.h"
#include "platform/process.h"

typedef struct Editor Editor;

// More matching lines than this and the search stops, saying there are more.
#define GLOBAL_SEARCH_MAX_RESULTS 50000
// The longest line of ripgrep's output that is read; longer ones (a path
// of several kilobytes) are passed over.
#define GLOBAL_SEARCH_LINE_MAX 4096

typedef struct GlobalSearch {
    Process *process; // NULL when no search is running
    isize found;
    // Output is cut into pieces anywhere: the start of a line whose end
    // has not come yet is kept here.
    u8 partial[GLOBAL_SEARCH_LINE_MAX];
    isize partial_len;
    bool overlong; // the line being read is too long, and is being skipped
    // The last line ripgrep printed as an error, to show if it fails.
    u8 error[200];
    isize error_len;
    bool error_ended; // that line is complete: another would replace it
} GlobalSearch;

// Starts a search for `pattern` in the files below `root`, ending any
// search already running, and opens the picker for its results. Whatever
// stops it from starting (no pattern, no ripgrep, no event loop) is said
// in the message line and is not a failure.
MUST_CHECK Status global_search_start(Editor *ed, Str pattern, Str root);

// Ends the search if one is running. The results already found stay.
void global_search_stop(Editor *ed);

#endif
